#include "dali_shell.h"
#include "dali_cli.h"
#include "dali_phy.h"
#include "dali_scheduler.h"
#include "dali_protocol.h"
#include "dali_control.h"
#include "dali_input_device.h"
#include "dali_input_config.h"
#include "dali_input_poll.h"
#include "dali_event.h"
#include "dali_discovery.h"
#include "dali_transport.h"
#include "dali_commissioning.h"
#include "dali_device_commissioning.h"
#include "dali_commissioning_audit.h"
#include "dali_snapshot.h"
#include "dali_restore.h"
#include "dali_memory.h"
#include "dali_gear_dt6.h"
#include "dali_gear_dt8.h"
#include "dali_lunatone.h"
#include "dali_steinel.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DALI_HOST_BUILD
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#define ESP_LOGE(tag, fmt, ...) ((void)(tag))
#define ESP_LOGW(tag, fmt, ...) ((void)(tag))
#define ESP_LOGI(tag, fmt, ...) ((void)(tag))
#endif

static const char *TAG = "DALI-SHELL";

static volatile bool s_trace_enabled;

/* ---------------------------------------------------------------------------
 * Session
 *
 * One session at a time; see the header for why. s_attached is what makes a
 * second attach fail, and what makes a workflow that outlives its front end
 * stop writing into a sink that has gone away.
 * --------------------------------------------------------------------------*/

static DaliShellSession s_session;
static bool             s_attached;

/*
 * Deferred output ring, for text produced on a task other than the one holding
 * the session. See defer_foreign_task_output in the header for why a socket
 * sink must never be called from the scheduler owner task.
 *
 * Fixed size and fixed line length: this exists to protect bus timing, so it
 * must not allocate and must not grow under load. A full ring drops the newest
 * line and counts it.
 */
#define SHELL_DEFERRED_LINES   16u
#define SHELL_DEFERRED_LINE_MAX 128u

static char     s_deferred[SHELL_DEFERRED_LINES][SHELL_DEFERRED_LINE_MAX];
static uint8_t  s_deferred_head;
static uint8_t  s_deferred_count;
static uint32_t s_deferred_dropped;

#ifndef DALI_HOST_BUILD
static portMUX_TYPE s_deferred_mux = portMUX_INITIALIZER_UNLOCKED;
#define SHELL_DEFERRED_ENTER() taskENTER_CRITICAL(&s_deferred_mux)
#define SHELL_DEFERRED_EXIT()  taskEXIT_CRITICAL(&s_deferred_mux)
/* The task that called dali_shell_attach(); output from any other task is
 * foreign and is deferred rather than written straight through. */
static TaskHandle_t s_session_task;
#define SHELL_ON_SESSION_TASK() (xTaskGetCurrentTaskHandle() == s_session_task)
#else
#define SHELL_DEFERRED_ENTER()  do {} while (0)
#define SHELL_DEFERRED_EXIT()   do {} while (0)
#define SHELL_ON_SESSION_TASK() true
#endif

/*
 * Line assembly for dali_shell_feed_byte(). Module scope rather than function
 * statics so that attaching clears it: a session that dropped mid-line would
 * otherwise leave its unterminated text to be prepended to the first command
 * the next operator types.
 */
static char    s_line[DALI_SHELL_LINE_MAX];
static uint8_t s_line_len;
static bool    s_line_overflowed;
/* Set after a CR, so the LF of a CRLF pair can be swallowed rather than read as
 * a second, empty line. */
static bool    s_line_last_was_cr;

static void shell_line_reset(void)
{
    s_line_len         = 0u;
    s_line_overflowed  = false;
    s_line_last_was_cr = false;
}

static void shell_deferred_reset(void)
{
    SHELL_DEFERRED_ENTER();
    s_deferred_head    = 0u;
    s_deferred_count   = 0u;
    s_deferred_dropped = 0u;
    SHELL_DEFERRED_EXIT();
}

static void shell_deferred_push(const char *text)
{
    SHELL_DEFERRED_ENTER();
    if (s_deferred_count >= SHELL_DEFERRED_LINES) {
        s_deferred_dropped++;
        SHELL_DEFERRED_EXIT();
        return;
    }
    uint8_t slot = (uint8_t)((s_deferred_head + s_deferred_count) % SHELL_DEFERRED_LINES);
    /* Truncation here costs the tail of one trace line, which is preferable to
     * either allocating or holding the critical section any longer. The
     * terminator is restored for the same reason shell_printf() restores it: a
     * queued line that loses its "\r\n" is flushed into the stream ahead of a
     * prompt and desynchronizes a client reading up to one. */
    size_t len = strlen(text);
    if (len >= SHELL_DEFERRED_LINE_MAX) {
        len = SHELL_DEFERRED_LINE_MAX - 3u;
        memcpy(s_deferred[slot], text, len);
        s_deferred[slot][len++] = '\r';
        s_deferred[slot][len++] = '\n';
    } else {
        memcpy(s_deferred[slot], text, len);
    }
    s_deferred[slot][len] = '\0';
    s_deferred_count++;
    SHELL_DEFERRED_EXIT();
}

/* Pop one line into caller storage; false when the ring is empty. */
static bool shell_deferred_pop(char *out, size_t cap)
{
    bool popped = false;
    SHELL_DEFERRED_ENTER();
    if (s_deferred_count > 0u) {
        const char *src = s_deferred[s_deferred_head];
        size_t len = strlen(src);
        if (len >= cap) {
            len = cap - 1u;
        }
        memcpy(out, src, len);
        out[len] = '\0';
        s_deferred_head = (uint8_t)((s_deferred_head + 1u) % SHELL_DEFERRED_LINES);
        s_deferred_count--;
        popped = true;
    }
    SHELL_DEFERRED_EXIT();
    return popped;
}

/*
 * Every byte the shell emits goes through here.
 *
 * The serial CLI this grew from called printf() directly, which is why a
 * network front end could not exist: its output went to the UART regardless of
 * who asked for it. Routing through the session's sink is what lets the same
 * verb print to a socket, to stdout, or into a test buffer without knowing
 * which.
 *
 * Output produced while nothing is attached is discarded rather than dropped
 * onto the UART, so a workflow finishing after its operator disconnected stays
 * silent instead of interleaving with the ESPHome logger.
 */
static void shell_printf(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));
static void shell_sink_write(void *ctx, const char *text);

static void shell_printf(const char *fmt, ...)
{
    if (!s_attached || s_session.out.write == NULL) {
        return;
    }

    /* Same fixed chunk dali_cli_printf() uses. */
    char    buf[DALI_CLI_FORMAT_MAX];
    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (written < 0) {
        return;
    }
    /*
     * A line longer than the buffer is clipped, and what it loses first is its
     * own "\r\n". That is not a cosmetic loss: the prompt is the only text this
     * shell writes without a terminator before it, which is what lets a client
     * read a reply up to the prompt and know it is complete. A clipped line
     * leaves the prompt written onto its end, and every such client waits for a
     * prompt that has already gone past. Restoring the terminator costs the
     * last two characters of a line that was being cut anyway.
     */
    if ((size_t)written >= sizeof(buf)) {
        buf[sizeof(buf) - 3u] = '\r';
        buf[sizeof(buf) - 2u] = '\n';
        buf[sizeof(buf) - 1u] = '\0';
    }
    shell_sink_write(NULL, buf);
}

/*
 * Printable name for a DaliError. The shell serves one session from one task,
 * and no output line carries two errors, so a single scratch buffer is enough
 * for the unknown-code case and every call site stays a plain %s.
 */
static const char *shell_err(DaliError err)
{
    static char buf[DALI_ERROR_TEXT_MAX];
    return dali_error_text(err, buf, sizeof(buf));
}

/*
 * The sink the shared dali_cli_* formatters print through, and the one place
 * every byte of shell output passes.
 *
 * Output raised on a foreign task is queued rather than written: on this build
 * that means `trace on` lines from the scheduler owner task, which must not be
 * allowed to block on a socket. See defer_foreign_task_output in the header.
 */
static void shell_sink_write(void *ctx, const char *text)
{
    (void)ctx;
    if (!s_attached || s_session.out.write == NULL || text == NULL) {
        return;
    }
    if (s_session.defer_foreign_task_output && !SHELL_ON_SESSION_TASK()) {
        shell_deferred_push(text);
        return;
    }
    s_session.out.write(s_session.out.ctx, text);
}

/*
 * True when the front end has gone away mid-workflow. Long walks poll this
 * between steps so a discover with forty addresses left stops holding the bus
 * for a reader that has disconnected.
 */
static bool shell_aborted(void)
{
    if (!s_attached) {
        return true;
    }
    if (s_session.aborted == NULL) {
        return false;
    }
    return s_session.aborted(s_session.abort_ctx);
}

/* Claims this session holds now, so its own claim never refuses its frames. */
static uint8_t s_bus_claims;

/* Claim the bus for a named long-running workflow, when the integration cares. */
static bool shell_bus_claim(const char *what)
{
    if (s_session.hooks.bus_claim == NULL) {
        return true;
    }
    if (!s_session.hooks.bus_claim(s_session.hooks.ctx, what)) {
        return false;
    }
    s_bus_claims++;
    return true;
}

static void shell_bus_release(void)
{
    if (s_session.hooks.bus_release != NULL) {
        if (s_bus_claims > 0u) {
            s_bus_claims--;
        }
        s_session.hooks.bus_release(s_session.hooks.ctx);
    }
}

/*
 * Is the bus held by a walk this session did not start: a scan from Home
 * Assistant? Then a frame the session sends would land between the walk's
 * queries, which is what reserving the bus for a scan rules out. Asked by the
 * two blocking primitives every verb reaches the bus through, so one check
 * covers every verb, multi-frame ones that take no claim included.
 */
static bool shell_bus_held_elsewhere(void)
{
    if (s_bus_claims > 0u || s_session.hooks.bus_held_elsewhere == NULL) {
        return false;
    }
    return s_session.hooks.bus_held_elsewhere(s_session.hooks.ctx);
}

/* Report a verb the session policy does not permit, in one wording. */
static bool shell_policy_allows(uint8_t flag, const char *verb)
{
    if ((s_session.policy & flag) != 0u) {
        return true;
    }
    shell_printf("%s: refused by session policy\r\n", verb);
    return false;
}

/* ---------------------------------------------------------------------------
 * Synchronous scheduler helper — device builds only
 *
 * Enqueues one transaction and blocks the calling task via FreeRTOS task
 * notification until the completion callback fires, or until the transport
 * budget for that transaction elapses (dali_transport_transaction_timeout_ms).
 * The DALI processing task must be calling dali_sched_run() concurrently.
 *
 * A wait that expires reports DALI_ERR_WAIT_EXPIRED, never DALI_ERR_TIMEOUT.
 * The transaction may still be queued or on the wire, so nothing is known
 * about the bus; TIMEOUT is what every caller reads as "nothing answered", and
 * a presence probe that read it that way would call an occupied address free.
 * --------------------------------------------------------------------------*/
#ifndef DALI_HOST_BUILD

#define SHELL_SYNC_SLOT_COUNT 4u
#define SHELL_RESET_WAIT_MS 1000u
#define SHELL_IDENTIFY_CYCLES 5u
#define SHELL_IDENTIFY_STEP_MS 1000u
#define SHELL_FIND_SWITCH_DEFAULT_SECONDS 30u
#define SHELL_FIND_SWITCH_MAX_SECONDS 300u
#define SHELL_SWITCH_MAPPING_MAX 32u
#define SHELL_INPUT_CACHE_MAX 16u
#define SHELL_SENSOR_VALUE_CACHE_MAX 64u
#define SHELL_CAPTURE_MAX 128u

typedef struct {
    TaskHandle_t waiting_task;
    DaliError    result;
    DaliFrame    reply;
    bool         has_reply;
    DaliSequenceResult sequence;
    bool         has_sequence;
    bool         in_use;
    bool         complete;
} DiagSyncCtx;

typedef struct {
    bool           valid;
    uint8_t        order;
    DaliInputEvent event;
    uint32_t       first_seen_us;
    uint32_t       seen_count;
} DiagSwitchMapping;

typedef struct {
    bool                     valid;
    DaliDiscoveryInputDevice input;
} DiagInputCacheEntry;

typedef enum {
    SHELL_CAPTURE_TX = 0,
    SHELL_CAPTURE_RX,
    SHELL_CAPTURE_EVENT,
} DiagCaptureKind;

typedef struct {
    bool              valid;
    DiagCaptureKind   kind;
    DaliFrame         frame;
    DaliInputEvent    event;
    bool              has_event;
    uint32_t          timestamp_us;
    uint32_t          since_tx_us;
    bool              has_since_tx;
} DiagCaptureRecord;

typedef struct {
    bool      valid;
    uint8_t   address;
    uint8_t   instance;
    bool      has_resolution;
    uint8_t   resolution;
    uint8_t   expected_bytes;
    DaliError result;
    uint32_t  timestamp_us;
    uint32_t  value;
    uint8_t   byte_count;
    bool      complete;
    DaliError byte_errors[4];
} DiagSensorValueCacheEntry;

/*
 * The sink handed to the shared dali_cli_* formatters, so the device and the
 * host tests exercise the same formatting code. It forwards to whichever front
 * end currently holds the session rather than to stdout.
 */
static const DaliCliOut s_out = { .write = shell_sink_write, .ctx = NULL };

static DiagSyncCtx s_diag_sync_slots[SHELL_SYNC_SLOT_COUNT];
static portMUX_TYPE s_diag_sync_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_diag_state_mux = portMUX_INITIALIZER_UNLOCKED;
static DaliFrame s_last_rx_frame;
static uint32_t  s_last_rx_timestamp_us;
static uint32_t  s_last_rx_since_tx_us;
static bool      s_last_rx_has_since_tx;
static bool      s_has_last_rx_frame;
static DaliDiscoveryInventory s_inventory;
/*
 * Working copy for every verb that builds or edits an inventory before
 * committing it to s_inventory.
 *
 * It must not be a stack local: the struct is nearly 5 KB against the shell
 * task's 8 KB stack, and a walk nests the discovery and transport frames on top
 * of it. As an automatic it overflowed the task and panicked the chip the
 * instant `discover` was typed — the ESPHome scan task keeps the same struct off
 * its own stack for the same reason.
 *
 * One buffer serves all of them because dali_shell_attach() admits a single
 * session and the session task runs one verb at a time, so no two of these
 * workflows are ever in flight together. Each user fills it completely before
 * reading it — dali_discovery_scan() resets it, shell_inventory_snapshot()
 * overwrites it — so nothing carries across commands.
 */
static DaliDiscoveryInventory s_inventory_scratch;
static DaliInputEventQueue s_event_queue;
static DiagSwitchMapping s_switch_mappings[SHELL_SWITCH_MAPPING_MAX];
static uint8_t s_switch_mapping_count;
static DiagInputCacheEntry s_input_cache[SHELL_INPUT_CACHE_MAX];
static DiagSensorValueCacheEntry s_sensor_value_cache[SHELL_SENSOR_VALUE_CACHE_MAX];
static DiagCaptureRecord s_capture[SHELL_CAPTURE_MAX];
static DiagCaptureRecord s_capture_export[SHELL_CAPTURE_MAX];
static uint8_t s_capture_head;
static uint8_t s_capture_count;
static uint32_t s_capture_dropped;
static bool s_capture_enabled;

static DiagSyncCtx *shell_sync_alloc_slot(TaskHandle_t waiting_task)
{
    DiagSyncCtx *slot = NULL;

    taskENTER_CRITICAL(&s_diag_sync_mux);
    for (uint8_t i = 0u; i < SHELL_SYNC_SLOT_COUNT; i++) {
        if (!s_diag_sync_slots[i].in_use) {
            s_diag_sync_slots[i] = (DiagSyncCtx){
                .waiting_task = waiting_task,
                .result       = DALI_ERR_WAIT_EXPIRED,
                .reply        = {0u, 0u},
                .has_reply    = false,
                .sequence     = { .failed_step = DALI_SEQUENCE_NO_FAILED_STEP },
                .has_sequence = false,
                .in_use       = true,
                .complete     = false,
            };
            slot = &s_diag_sync_slots[i];
            break;
        }
    }
    taskEXIT_CRITICAL(&s_diag_sync_mux);

    return slot;
}

static void shell_sync_release_slot(DiagSyncCtx *ctx)
{
    if (ctx == NULL) {
        return;
    }

    taskENTER_CRITICAL(&s_diag_sync_mux);
    ctx->waiting_task = NULL;
    ctx->in_use       = false;
    ctx->complete     = false;
    taskEXIT_CRITICAL(&s_diag_sync_mux);
}

static void shell_sync_cb(DaliError result, const DaliFrame *reply, void *cb_ctx)
{
    DiagSyncCtx *ctx = (DiagSyncCtx *)cb_ctx;
    if (ctx == NULL) {
        return;
    }

    TaskHandle_t notify_task = NULL;

    taskENTER_CRITICAL(&s_diag_sync_mux);
    ctx->result       = result;
    ctx->has_reply    = (reply != NULL);
    ctx->has_sequence = false;
    if (reply != NULL) {
        ctx->reply = *reply;
    }
    ctx->complete = true;
    if (ctx->waiting_task != NULL) {
        notify_task = ctx->waiting_task;
    } else {
        ctx->in_use = false;
    }
    taskEXIT_CRITICAL(&s_diag_sync_mux);

    if (notify_task != NULL) {
        xTaskNotifyGive(notify_task);
    }
}

static void shell_sequence_sync_cb(const DaliSequenceResult *result, void *cb_ctx)
{
    DiagSyncCtx *ctx = (DiagSyncCtx *)cb_ctx;
    if (ctx == NULL || result == NULL) {
        return;
    }

    TaskHandle_t notify_task = NULL;

    taskENTER_CRITICAL(&s_diag_sync_mux);
    ctx->result       = result->result;
    ctx->sequence     = *result;
    ctx->has_sequence = true;
    ctx->has_reply    = dali_sequence_result_last_reply(result, &ctx->reply);
    ctx->complete = true;
    if (ctx->waiting_task != NULL) {
        notify_task = ctx->waiting_task;
    } else {
        ctx->in_use = false;
    }
    taskEXIT_CRITICAL(&s_diag_sync_mux);

    if (notify_task != NULL) {
        xTaskNotifyGive(notify_task);
    }
}

static bool shell_sync_complete(DiagSyncCtx *ctx)
{
    bool complete;

    taskENTER_CRITICAL(&s_diag_sync_mux);
    complete = ctx->complete;
    taskEXIT_CRITICAL(&s_diag_sync_mux);

    return complete;
}

/* Runs on the DALI scheduler owner task inside the reset admission barrier. */
static void shell_reset_owner_cb(void *cb_ctx)
{
    DaliError result = dali_phy_reset();
    shell_sync_cb(result, NULL, cb_ctx);
}

static DaliError shell_reset_sync(void)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();
    (void)ulTaskNotifyTake(pdTRUE, 0u);

    DiagSyncCtx *ctx = shell_sync_alloc_slot(current_task);
    if (ctx == NULL) {
        return DALI_ERR_BUSY;
    }

    DaliError err = dali_sched_request_reset(shell_reset_owner_cb, ctx);
    if (err != DALI_OK) {
        shell_sync_release_slot(ctx);
        return err;
    }

    TickType_t wait_ticks = pdMS_TO_TICKS(SHELL_RESET_WAIT_MS);
    TickType_t start_tick = xTaskGetTickCount();
    while (!shell_sync_complete(ctx)) {
        TickType_t elapsed = xTaskGetTickCount() - start_tick;
        if (elapsed >= wait_ticks) {
            break;
        }
        (void)ulTaskNotifyTake(pdTRUE, wait_ticks - elapsed);
    }

    DaliError result = DALI_ERR_WAIT_EXPIRED;
    bool completed;
    taskENTER_CRITICAL(&s_diag_sync_mux);
    completed = ctx->complete;
    if (completed) {
        result = ctx->result;
        ctx->waiting_task = NULL;
        ctx->in_use = false;
        ctx->complete = false;
    } else {
        /* A late owner callback releases the slot after seeing no waiter. */
        ctx->waiting_task = NULL;
    }
    taskEXIT_CRITICAL(&s_diag_sync_mux);

    if (completed) {
        /* The owner callback notifies just before returning; wait for the
         * scheduler to lower the admission barrier as the final reset fence. */
        while (dali_sched_reset_pending()) {
            vTaskDelay(1u);
        }
    }
    return result;
}

/*
 * Enqueue frame and wait for its completion, for as long as its retry budget
 * can take plus queue headroom. retries_left is the scheduler retry budget
 * after the first attempt. reply_out may be NULL when the reply data is not
 * needed.
 */
static DaliError shell_sched_sync_impl(const DaliFrame *frame,
                                       bool needs_reply,
                                       uint8_t retries_left,
                                       bool send_twice,
                                       DaliFrame *reply_out,
                                       bool honor_abort)
{
    if (frame == NULL) {
        return DALI_ERR_INVALID;
    }
    /*
     * The abort check lives at this level because it is the one blocking
     * primitive every verb reaches the bus through. A walk that shared code
     * owns — dali_discovery_scan() runs all 64 addresses itself — then stops at
     * its next frame without that module needing to know a front end can
     * vanish, and a ten-second identify blink stops on its next step.
     */
    if (honor_abort && shell_aborted()) {
        return DALI_ERR_CANCELLED;
    }
    if (shell_bus_held_elsewhere()) {
        return DALI_ERR_BUSY;
    }

    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();
    (void)ulTaskNotifyTake(pdTRUE, 0u);

    DiagSyncCtx *ctx = shell_sync_alloc_slot(current_task);
    if (ctx == NULL) {
        return DALI_ERR_BUSY;
    }

    DaliTransaction txn = {
        .frame        = *frame,
        .needs_reply  = needs_reply,
        .send_twice   = send_twice,
        .retries_left = retries_left,
        .on_complete  = shell_sync_cb,
        .cb_ctx       = ctx,
    };
    DaliError err = dali_sched_enqueue(&txn);
    if (err != DALI_OK) {
        shell_sync_release_slot(ctx);
        return err;
    }

    TickType_t wait_ticks =
        pdMS_TO_TICKS(dali_transport_transaction_timeout_ms(retries_left));
    TickType_t start_tick = xTaskGetTickCount();
    while (!shell_sync_complete(ctx)) {
        TickType_t elapsed = xTaskGetTickCount() - start_tick;
        if (elapsed >= wait_ticks) {
            break;
        }
        (void)ulTaskNotifyTake(pdTRUE, wait_ticks - elapsed);
    }

    DaliError result = DALI_ERR_WAIT_EXPIRED;
    DaliFrame reply = {0u, 0u};
    bool has_reply = false;
    bool completed = false;

    taskENTER_CRITICAL(&s_diag_sync_mux);
    completed = ctx->complete;
    if (completed) {
        result    = ctx->result;
        has_reply = ctx->has_reply;
        reply     = ctx->reply;
        ctx->waiting_task = NULL;
        ctx->in_use       = false;
        ctx->complete     = false;
    } else {
        ctx->waiting_task = NULL;
    }
    taskEXIT_CRITICAL(&s_diag_sync_mux);

    if (completed && reply_out != NULL && has_reply) {
        *reply_out = reply;
    }
    return result;
}

static DaliError shell_sched_sync(const DaliFrame *frame, bool needs_reply,
                                  uint8_t retries_left, bool send_twice,
                                  DaliFrame *reply_out)
{
    return shell_sched_sync_impl(frame,
                                 needs_reply,
                                 retries_left,
                                 send_twice,
                                 reply_out,
                                 true);
}

/* Fill an outcome that never reached a completion callback. */
static void shell_sequence_result_init(DaliSequenceResult *result_out,
                                      DaliError result)
{
    if (result_out == NULL) {
        return;
    }

    *result_out = (DaliSequenceResult){
        .result      = result,
        .failed_step = DALI_SEQUENCE_NO_FAILED_STEP,
    };
}

/*
 * Enqueue a sequence and wait for it. result_out receives the per-step outcome,
 * including any backward frame each step produced; pass NULL when only the
 * overall error matters. result_out is written on every path, so callers may
 * read it whatever this returns.
 */
static DaliError shell_sched_sequence_sync(DaliSequence *seq,
                                          DaliSequenceResult *result_out)
{
    shell_sequence_result_init(result_out, DALI_ERR_INVALID);

    if (seq == NULL) {
        return DALI_ERR_INVALID;
    }
    /* Same abort contract as shell_sched_sync(); see the note there. */
    if (shell_aborted()) {
        shell_sequence_result_init(result_out, DALI_ERR_CANCELLED);
        return DALI_ERR_CANCELLED;
    }
    if (shell_bus_held_elsewhere()) {
        shell_sequence_result_init(result_out, DALI_ERR_BUSY);
        return DALI_ERR_BUSY;
    }

    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();
    (void)ulTaskNotifyTake(pdTRUE, 0u);

    DiagSyncCtx *ctx = shell_sync_alloc_slot(current_task);
    if (ctx == NULL) {
        shell_sequence_result_init(result_out, DALI_ERR_BUSY);
        return DALI_ERR_BUSY;
    }

    seq->on_complete = shell_sequence_sync_cb;
    seq->cb_ctx = ctx;

    DaliError err = dali_sched_enqueue_sequence(seq);
    if (err != DALI_OK) {
        shell_sync_release_slot(ctx);
        shell_sequence_result_init(result_out, err);
        return err;
    }

    /* A multi-step sequence can outlast the single-frame wait several times
     * over, so size the budget from the sequence itself. */
    TickType_t wait_ticks = pdMS_TO_TICKS(dali_transport_sequence_timeout_ms(seq));
    TickType_t start_tick = xTaskGetTickCount();
    while (!shell_sync_complete(ctx)) {
        TickType_t elapsed = xTaskGetTickCount() - start_tick;
        if (elapsed >= wait_ticks) {
            break;
        }
        (void)ulTaskNotifyTake(pdTRUE, wait_ticks - elapsed);
    }

    DaliError result = DALI_ERR_WAIT_EXPIRED;
    DaliSequenceResult sequence = { .failed_step = DALI_SEQUENCE_NO_FAILED_STEP };
    bool has_sequence = false;
    bool completed = false;

    taskENTER_CRITICAL(&s_diag_sync_mux);
    completed = ctx->complete;
    if (completed) {
        result       = ctx->result;
        sequence     = ctx->sequence;
        has_sequence = ctx->has_sequence;
        ctx->waiting_task = NULL;
        ctx->in_use       = false;
        ctx->complete     = false;
    } else {
        ctx->waiting_task = NULL;
    }
    taskEXIT_CRITICAL(&s_diag_sync_mux);

    if (result_out != NULL) {
        /* A wait that timed out never reached the completion callback, so carry
         * the wait result on an otherwise empty outcome. */
        if (!has_sequence) {
            sequence.result = result;
        }
        *result_out = sequence;
    }
    return result;
}

static DaliError shell_discovery_transact(const DaliFrame *frame,
                                         bool needs_reply,
                                         uint8_t retries_left,
                                         bool send_twice,
                                         DaliFrame *reply_out,
                                         void *ctx)
{
    (void)ctx;
    return shell_sched_sync(frame,
                           needs_reply,
                           retries_left,
                           send_twice,
                           reply_out);
}

static DaliError shell_discovery_cleanup_transact(const DaliFrame *frame,
                                                  bool needs_reply,
                                                  uint8_t retries_left,
                                                  bool send_twice,
                                                  DaliFrame *reply_out,
                                                  void *ctx)
{
    (void)ctx;
    return shell_sched_sync_impl(frame,
                                 needs_reply,
                                 retries_left,
                                 send_twice,
                                 reply_out,
                                 false);
}

/*
 * Settle waits for shared protocol code. Sleeping the calling task is correct
 * here: every shell workflow already holds the bus for its duration, so nothing
 * else is waiting on this task to make progress.
 */
static void shell_discovery_delay_ms(uint32_t ms, void *ctx)
{
    (void)ctx;
#ifndef DALI_HOST_BUILD
    vTaskDelay(pdMS_TO_TICKS(ms));
#else
    (void)ms;
#endif
}

/* Atomic-group half of the transport: shared protocol code that needs a DTR
 * setup and its consuming command to stay together gets that here too, not just
 * in the ESPHome scan task. */
static DaliError shell_discovery_sequence_transact(const DaliSequence *seq,
                                                  DaliSequenceResult *result_out,
                                                  void *ctx)
{
    (void)ctx;
    if (seq == NULL) {
        return DALI_ERR_INVALID;
    }

    /* shell_sched_sequence_sync installs its own completion callback. */
    DaliSequence local = *seq;
    return shell_sched_sequence_sync(&local, result_out);
}

/*
 * The blocking transport every device front end shares. A host test attaches a
 * scripted transport instead, which is what lets the long workflows below be
 * exercised without a bus.
 */
const DaliTransport *dali_shell_device_transport(void)
{
    static const DaliTransport transport = {
        .transact          = shell_discovery_transact,
        .transact_sequence = shell_discovery_sequence_transact,
        .ctx               = NULL,
        .transact_cleanup  = shell_discovery_cleanup_transact,
        .delay_ms          = shell_discovery_delay_ms,
    };
    return &transport;
}

/* Every workflow reaches the bus through whatever the attached session bound,
 * never through a transport chosen here. */
static DaliDiscoveryTransport shell_discovery_transport(void)
{
    return s_session.transport;
}

static int shell_frame_hex_width(const DaliFrame *frame)
{
    return (int)((frame->bit_length + 3u) / 4u);
}

static void shell_print_frame(const char *prefix, const DaliFrame *frame)
{
    dali_cli_print_frame(&s_out, prefix, frame);
}

static void shell_store_last_rx(const DaliSchedTraceEvent *event)
{
    if (event == NULL || event->direction != DALI_SCHED_TRACE_RX) {
        return;
    }

    taskENTER_CRITICAL(&s_diag_state_mux);
    s_last_rx_frame        = event->frame;
    s_last_rx_timestamp_us = event->timestamp_us;
    s_last_rx_since_tx_us  = event->since_tx_us;
    s_last_rx_has_since_tx = event->has_since_tx;
    s_has_last_rx_frame    = true;
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_inventory_reset(void)
{
    taskENTER_CRITICAL(&s_diag_state_mux);
    (void)dali_discovery_inventory_reset(&s_inventory);
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_last_rx_reset(void)
{
    taskENTER_CRITICAL(&s_diag_state_mux);
    s_last_rx_frame        = (DaliFrame){0u, 0u};
    s_last_rx_timestamp_us = 0u;
    s_last_rx_since_tx_us  = 0u;
    s_last_rx_has_since_tx = false;
    s_has_last_rx_frame    = false;
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_inventory_replace(const DaliDiscoveryInventory *inventory)
{
    if (inventory == NULL) {
        return;
    }

    taskENTER_CRITICAL(&s_diag_state_mux);
    s_inventory = *inventory;
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static bool shell_inventory_snapshot(DaliDiscoveryInventory *out)
{
    if (out == NULL) {
        return false;
    }

    taskENTER_CRITICAL(&s_diag_state_mux);
    *out = s_inventory;
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return out->valid;
}

static void shell_events_reset(void)
{
    taskENTER_CRITICAL(&s_diag_state_mux);
    (void)dali_event_queue_init(&s_event_queue);
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static bool shell_event_pop(DaliInputEventRecord *out)
{
    bool popped;

    taskENTER_CRITICAL(&s_diag_state_mux);
    popped = dali_event_queue_pop(&s_event_queue, out);
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return popped;
}

static uint32_t shell_event_queue_dropped_snapshot(void)
{
    uint32_t dropped;

    taskENTER_CRITICAL(&s_diag_state_mux);
    dropped = dali_event_queue_dropped(&s_event_queue);
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return dropped;
}

static uint8_t shell_event_queue_count_snapshot(void)
{
    uint8_t count;

    taskENTER_CRITICAL(&s_diag_state_mux);
    count = dali_event_queue_count(&s_event_queue);
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return count;
}

static void shell_switch_mappings_reset(void)
{
    taskENTER_CRITICAL(&s_diag_state_mux);
    memset(s_switch_mappings, 0, sizeof(s_switch_mappings));
    s_switch_mapping_count = 0u;
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_input_cache_reset(void)
{
    taskENTER_CRITICAL(&s_diag_state_mux);
    memset(s_input_cache, 0, sizeof(s_input_cache));
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_sensor_value_cache_reset(void)
{
    taskENTER_CRITICAL(&s_diag_state_mux);
    memset(s_sensor_value_cache, 0, sizeof(s_sensor_value_cache));
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_sensor_value_cache_store(uint8_t addr,
                                          const DaliInputInstanceInfo *info,
                                          uint8_t expected_bytes,
                                          DaliError result,
                                          const DaliInputPollResult *poll)
{
    if (info == NULL || addr >= DALI_SHORT_ADDRESS_COUNT ||
        info->instance >= DALI_INPUT_MAX_INSTANCES) {
        return;
    }

    taskENTER_CRITICAL(&s_diag_state_mux);
    uint8_t slot = SHELL_SENSOR_VALUE_CACHE_MAX;
    for (uint8_t i = 0u; i < SHELL_SENSOR_VALUE_CACHE_MAX; i++) {
        if (s_sensor_value_cache[i].valid &&
            s_sensor_value_cache[i].address == addr &&
            s_sensor_value_cache[i].instance == info->instance) {
            slot = i;
            break;
        }
        if (!s_sensor_value_cache[i].valid && slot == SHELL_SENSOR_VALUE_CACHE_MAX) {
            slot = i;
        }
    }
    if (slot == SHELL_SENSOR_VALUE_CACHE_MAX) {
        slot = (uint8_t)(((uint16_t)addr + info->instance) %
                         SHELL_SENSOR_VALUE_CACHE_MAX);
    }

    DiagSensorValueCacheEntry *entry = &s_sensor_value_cache[slot];
    *entry = (DiagSensorValueCacheEntry){
        .valid          = true,
        .address        = addr,
        .instance       = info->instance,
        .has_resolution = info->has_resolution,
        .resolution     = info->resolution,
        .expected_bytes = expected_bytes,
        .result         = result,
        .timestamp_us   = (uint32_t)esp_timer_get_time(),
        .value          = poll != NULL ? poll->value.value : 0u,
        .byte_count     = poll != NULL ? poll->value.byte_count : 0u,
        .complete       = poll != NULL ? poll->value.complete : false,
    };
    for (uint8_t i = 0u; i < 4u; i++) {
        entry->byte_errors[i] = poll != NULL ? poll->byte_errors[i] : DALI_ERR_INVALID;
    }
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static bool shell_sensor_value_cache_lookup(uint8_t addr,
                                           uint8_t instance,
                                           DiagSensorValueCacheEntry *out)
{
    if (out == NULL || addr >= DALI_SHORT_ADDRESS_COUNT ||
        instance >= DALI_INPUT_MAX_INSTANCES) {
        return false;
    }

    bool found = false;
    taskENTER_CRITICAL(&s_diag_state_mux);
    for (uint8_t i = 0u; i < SHELL_SENSOR_VALUE_CACHE_MAX; i++) {
        if (s_sensor_value_cache[i].valid &&
            s_sensor_value_cache[i].address == addr &&
            s_sensor_value_cache[i].instance == instance) {
            *out = s_sensor_value_cache[i];
            found = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return found;
}

static void shell_input_cache_store(const DaliDiscoveryInputDevice *input)
{
    if (input == NULL || input->device.address >= DALI_SHORT_ADDRESS_COUNT) {
        return;
    }

    taskENTER_CRITICAL(&s_diag_state_mux);
    uint8_t slot = SHELL_INPUT_CACHE_MAX;
    for (uint8_t i = 0u; i < SHELL_INPUT_CACHE_MAX; i++) {
        if (s_input_cache[i].valid &&
            s_input_cache[i].input.device.address == input->device.address) {
            slot = i;
            break;
        }
        if (!s_input_cache[i].valid && slot == SHELL_INPUT_CACHE_MAX) {
            slot = i;
        }
    }
    if (slot == SHELL_INPUT_CACHE_MAX) {
        slot = (uint8_t)(input->device.address % SHELL_INPUT_CACHE_MAX);
    }
    s_input_cache[slot] = (DiagInputCacheEntry){
        .valid = true,
        .input = *input,
    };
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static bool shell_input_cache_lookup(uint8_t addr, DaliDiscoveryInputDevice *out)
{
    if (out == NULL || addr >= DALI_SHORT_ADDRESS_COUNT) {
        return false;
    }

    bool found = false;

    taskENTER_CRITICAL(&s_diag_state_mux);
    for (uint8_t i = 0u; i < SHELL_INPUT_CACHE_MAX; i++) {
        if (s_input_cache[i].valid &&
            s_input_cache[i].input.device.address == addr) {
            *out = s_input_cache[i].input;
            found = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return found;
}

static bool shell_event_is_switch_candidate(const DaliInputEvent *event)
{
    if (dali_event_is_switch_mapping_candidate(event)) {
        return true;
    }
    if (event == NULL ||
        event->frame_kind != DALI_EVENT_FRAME_INPUT_24BIT ||
        event->source.scheme != DALI_EVENT_SOURCE_DEVICE_INSTANCE ||
        !event->source.has_device_address ||
        !event->source.has_instance ||
        event->event_information != DALI_DT301_EVENT_DOUBLE_PRESS) {
        return false;
    }

    /* Device/Instance events omit instance type. Resolve it from the most
     * recent input-device discovery rather than guessing from the event value. */
    DaliDiscoveryInputDevice input;
    if (!shell_input_cache_lookup(event->source.device_address, &input) ||
        !input.device.has_instance_count ||
        event->source.instance >= input.device.instance_count ||
        event->source.instance >= DALI_INPUT_MAX_INSTANCES) {
        return false;
    }

    uint8_t instance = event->source.instance;
    const DaliInputInstanceInfo *info = &input.device.instances[instance];
    return input.instance_type_errors[instance] == DALI_OK &&
           info->has_type &&
           info->type == DALI_INPUT_INSTANCE_TYPE_PUSH_BUTTON;
}

static bool shell_event_same_source(const DaliInputEvent *a, const DaliInputEvent *b)
{
    return a != NULL && b != NULL &&
           a->frame_kind == b->frame_kind &&
           a->raw.bit_length == b->raw.bit_length &&
           a->raw.data == b->raw.data;
}

static bool shell_record_switch_mapping(const DaliInputEventRecord *record)
{
    if (record == NULL) {
        return false;
    }

    bool recorded = false;

    taskENTER_CRITICAL(&s_diag_state_mux);
    for (uint8_t i = 0u; i < s_switch_mapping_count; i++) {
        if (shell_event_same_source(&s_switch_mappings[i].event, &record->event)) {
            s_switch_mappings[i].seen_count++;
            taskEXIT_CRITICAL(&s_diag_state_mux);
            return false;
        }
    }

    if (s_switch_mapping_count < SHELL_SWITCH_MAPPING_MAX) {
        DiagSwitchMapping *mapping = &s_switch_mappings[s_switch_mapping_count];
        *mapping = (DiagSwitchMapping){
            .valid         = true,
            .order         = (uint8_t)(s_switch_mapping_count + 1u),
            .event         = record->event,
            .first_seen_us = record->timestamp_us,
            .seen_count    = 1u,
        };
        s_switch_mapping_count++;
        recorded = true;
    }
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return recorded;
}

static uint8_t shell_switch_mappings_snapshot(DiagSwitchMapping *out,
                                             uint8_t capacity)
{
    uint8_t total;
    uint8_t count;

    taskENTER_CRITICAL(&s_diag_state_mux);
    total = s_switch_mapping_count;
    count = total;
    if (out != NULL && count > 0u) {
        if (count > capacity) {
            count = capacity;
        }
        memcpy(out, s_switch_mappings, sizeof(out[0]) * count);
    }
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return total;
}

static const char *shell_capture_kind_name(DiagCaptureKind kind)
{
    switch (kind) {
        case SHELL_CAPTURE_TX:
            return "tx";
        case SHELL_CAPTURE_RX:
            return "rx";
        case SHELL_CAPTURE_EVENT:
            return "event";
        default:
            return "unknown";
    }
}

static const char *shell_sched_state_name(DaliSchedState state)
{
    switch (state) {
        case DALI_SCHED_IDLE:
            return "idle";
        case DALI_SCHED_TX:
            return "tx";
        case DALI_SCHED_WAIT_SETTLE:
            return "wait-settle";
        case DALI_SCHED_WAIT_REPLY:
            return "wait-reply";
        default:
            return "unknown";
    }
}

static void shell_capture_reset(void)
{
    taskENTER_CRITICAL(&s_diag_state_mux);
    memset(s_capture, 0, sizeof(s_capture));
    s_capture_head = 0u;
    s_capture_count = 0u;
    s_capture_dropped = 0u;
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_capture_set_enabled(bool enabled)
{
    taskENTER_CRITICAL(&s_diag_state_mux);
    s_capture_enabled = enabled;
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_capture_push(const DiagCaptureRecord *record)
{
    if (record == NULL) {
        return;
    }

    taskENTER_CRITICAL(&s_diag_state_mux);
    if (!s_capture_enabled) {
        taskEXIT_CRITICAL(&s_diag_state_mux);
        return;
    }

    uint8_t index;
    if (s_capture_count < SHELL_CAPTURE_MAX) {
        index = (uint8_t)((s_capture_head + s_capture_count) % SHELL_CAPTURE_MAX);
        s_capture_count++;
    } else {
        index = s_capture_head;
        s_capture_head = (uint8_t)((s_capture_head + 1u) % SHELL_CAPTURE_MAX);
        s_capture_dropped++;
    }
    s_capture[index] = *record;
    s_capture[index].valid = true;
    taskEXIT_CRITICAL(&s_diag_state_mux);
}

static void shell_capture_push_trace(const DaliSchedTraceEvent *event)
{
    if (event == NULL) {
        return;
    }

    DiagCaptureRecord record = {
        .valid        = true,
        .kind         = event->direction == DALI_SCHED_TRACE_TX
                      ? SHELL_CAPTURE_TX
                      : SHELL_CAPTURE_RX,
        .frame        = event->frame,
        .timestamp_us = event->timestamp_us,
        .since_tx_us  = event->since_tx_us,
        .has_since_tx = event->has_since_tx,
    };
    shell_capture_push(&record);
}

static void shell_capture_push_event(const DaliInputEventRecord *event_record)
{
    if (event_record == NULL) {
        return;
    }

    DiagCaptureRecord record = {
        .valid        = true,
        .kind         = SHELL_CAPTURE_EVENT,
        .frame        = event_record->event.raw,
        .event        = event_record->event,
        .has_event    = true,
        .timestamp_us = event_record->timestamp_us,
    };
    shell_capture_push(&record);
}

static uint8_t shell_capture_snapshot(DiagCaptureRecord *out,
                                     uint8_t capacity,
                                     uint32_t *dropped_out,
                                     bool *enabled_out)
{
    uint8_t count;

    taskENTER_CRITICAL(&s_diag_state_mux);
    count = s_capture_count;
    if (out != NULL && capacity > 0u) {
        uint8_t copy_count = count > capacity ? capacity : count;
        for (uint8_t i = 0u; i < copy_count; i++) {
            uint8_t index = (uint8_t)((s_capture_head + i) % SHELL_CAPTURE_MAX);
            out[i] = s_capture[index];
        }
    }
    if (dropped_out != NULL) {
        *dropped_out = s_capture_dropped;
    }
    if (enabled_out != NULL) {
        *enabled_out = s_capture_enabled;
    }
    taskEXIT_CRITICAL(&s_diag_state_mux);
    return count;
}

static void shell_print_event_json_fields(const DaliInputEvent *event)
{
    if (event == NULL) {
        return;
    }

    shell_printf(", \"frame_kind\": \"%s\"",
           dali_event_frame_kind_name(event->frame_kind));

    if (event->frame_kind == DALI_EVENT_FRAME_LEGACY_16BIT) {
        shell_printf(", \"address_byte\": %u, \"address_byte_hex\": \"0x%02X\"",
               (unsigned)event->address_byte,
               (unsigned)event->address_byte);
        shell_printf(", \"address_kind\": \"%s\"",
               dali_event_address_kind_name(event->address_kind));
        if (event->address_kind == DALI_EVENT_ADDRESS_SHORT ||
            event->address_kind == DALI_EVENT_ADDRESS_GROUP) {
            shell_printf(", \"address\": %u", (unsigned)event->address);
        }
        shell_printf(", \"selector\": %s",
               event->address_selector ? "true" : "false");
        shell_printf(", \"action_code\": %u", (unsigned)event->legacy_data);
        shell_printf(", \"action_hex\": \"0x%02X\"",
               (unsigned)event->legacy_data);
        shell_printf(", \"action\": \"%s\"", dali_event_action_name(event));
        return;
    }

    shell_printf(", \"source_scheme\": \"%s\"",
           dali_event_source_scheme_name(event->source.scheme));
    if (event->source.has_device_address) {
        shell_printf(", \"device_address\": %u",
               (unsigned)event->source.device_address);
    }
    if (event->source.has_device_group) {
        shell_printf(", \"device_group\": %u",
               (unsigned)event->source.device_group);
    }
    if (event->source.has_instance) {
        shell_printf(", \"instance\": %u", (unsigned)event->source.instance);
    }
    if (event->source.has_instance_group) {
        shell_printf(", \"instance_group\": %u",
               (unsigned)event->source.instance_group);
    }
    if (event->source.has_instance_type) {
        shell_printf(", \"instance_type\": %u",
               (unsigned)event->source.instance_type);
    }

    if (event->frame_kind == DALI_EVENT_FRAME_INPUT_24BIT) {
        shell_printf(", \"event_information\": %u",
               (unsigned)event->event_information);
        shell_printf(", \"event_information_hex\": \"0x%03X\"",
               (unsigned)event->event_information);
    }
    shell_printf(", \"action\": \"%s\"", dali_event_action_name(event));
}

static void shell_print_capture_json(void)
{
    uint32_t dropped = 0u;
    bool enabled = false;
    uint8_t count = shell_capture_snapshot(s_capture_export,
                                          SHELL_CAPTURE_MAX,
                                          &dropped,
                                          &enabled);

    shell_printf("  \"capture\": {\r\n");
    shell_printf("    \"enabled\": %s,\r\n", enabled ? "true" : "false");
    shell_printf("    \"count\": %u,\r\n", (unsigned)count);
    shell_printf("    \"dropped\": %" PRIu32 ",\r\n", dropped);
    shell_printf("    \"records\": [\r\n");
    for (uint8_t i = 0u; i < count; i++) {
        const DiagCaptureRecord *record = &s_capture_export[i];
        if (i > 0u) {
            shell_printf(",\r\n");
        }
        shell_printf("      { \"kind\": \"%s\", \"timestamp_us\": %" PRIu32,
               shell_capture_kind_name(record->kind),
               record->timestamp_us);
        shell_printf(", \"raw\": \"0x%0*" PRIX32 "\"",
               shell_frame_hex_width(&record->frame),
               record->frame.data);
        shell_printf(", \"raw_bits\": %u", (unsigned)record->frame.bit_length);
        if (record->has_since_tx) {
            shell_printf(", \"since_tx_us\": %" PRIu32, record->since_tx_us);
        }
        if (record->has_event) {
            shell_print_event_json_fields(&record->event);
        }
        shell_printf(" }");
    }
    shell_printf("\r\n    ]\r\n");
    shell_printf("  }");
}

static void shell_print_event_record(const char *prefix,
                                    const DaliInputEventRecord *record)
{
    if (record == NULL) {
        return;
    }

    const DaliInputEvent *event = &record->event;
    shell_printf("%sraw=0x%0*" PRIX32 " frame=%s",
           prefix,
           shell_frame_hex_width(&event->raw),
           event->raw.data,
           dali_event_frame_kind_name(event->frame_kind));

    if (event->frame_kind == DALI_EVENT_FRAME_LEGACY_16BIT) {
        shell_printf(" addr_byte=0x%02X kind=%s",
               (unsigned)event->address_byte,
               dali_event_address_kind_name(event->address_kind));
        if (event->address_kind == DALI_EVENT_ADDRESS_SHORT ||
            event->address_kind == DALI_EVENT_ADDRESS_GROUP) {
            shell_printf(" addr=%u", (unsigned)event->address);
        }
        shell_printf(" selector=%u", event->address_selector ? 1u : 0u);
        shell_printf(" action=0x%02X %s time=%" PRIu32 "us\r\n",
               (unsigned)event->legacy_data,
               dali_event_action_name(event),
               record->timestamp_us);
        return;
    }

    shell_printf(" source=%s",
           dali_event_source_scheme_name(event->source.scheme));
    if (event->source.has_device_address) {
        shell_printf(" device_address=%u", (unsigned)event->source.device_address);
    }
    if (event->source.has_device_group) {
        shell_printf(" device_group=%u", (unsigned)event->source.device_group);
    }
    if (event->source.has_instance) {
        shell_printf(" instance=%u", (unsigned)event->source.instance);
    }
    if (event->source.has_instance_group) {
        shell_printf(" instance_group=%u", (unsigned)event->source.instance_group);
    }
    if (event->source.has_instance_type) {
        shell_printf(" instance_type=%u", (unsigned)event->source.instance_type);
    }

    if (event->frame_kind == DALI_EVENT_FRAME_INPUT_24BIT) {
        shell_printf(" event_information=0x%03X %s",
               (unsigned)event->event_information,
               dali_event_action_name(event));
    } else {
        shell_printf(" %s", dali_event_action_name(event));
    }
    shell_printf(" time=%" PRIu32 "us\r\n", record->timestamp_us);
}

/*
 * Scheduler subscribers. Registered once by dali_shell_init() and never
 * removed, so both run whether or not a front end holds the session; with
 * nothing attached they simply fill caches that the next attach clears.
 */
void dali_shell_on_event(const DaliFrame *frame, void *ctx)
{
    (void)ctx;

    DaliInputEventRecord record = {
        .timestamp_us = (uint32_t)esp_timer_get_time(),
    };
    if (dali_event_parse_frame(frame, &record.event) != DALI_OK) {
        return;
    }

    taskENTER_CRITICAL(&s_diag_state_mux);
    (void)dali_event_queue_push(&s_event_queue, &record);
    taskEXIT_CRITICAL(&s_diag_state_mux);

    shell_capture_push_event(&record);
}

void dali_shell_on_trace(const DaliSchedTraceEvent *event, void *ctx)
{
    (void)ctx;

    shell_store_last_rx(event);
    shell_capture_push_trace(event);

    if (!s_trace_enabled || event == NULL) {
        return;
    }

    const DaliFrame *frame = &event->frame;
    unsigned bits = (unsigned)frame->bit_length;

    if (event->direction == DALI_SCHED_TRACE_TX) {
        shell_printf("[BUS] TX 0x%0*" PRIX32 " (%u-bit)\r\n",
               shell_frame_hex_width(frame),
               frame->data,
               bits);
    } else if (event->has_since_tx) {
        uint32_t tenths_ms = (event->since_tx_us + 50u) / 100u;
        shell_printf("[BUS] RX 0x%0*" PRIX32 " (%u-bit, %" PRIu32 ".%" PRIu32 " ms after TX)\r\n",
               shell_frame_hex_width(frame),
               frame->data,
               bits,
               tenths_ms / 10u,
               tenths_ms % 10u);
    } else {
        shell_printf("[BUS] RX 0x%0*" PRIX32 " (%u-bit)\r\n",
               shell_frame_hex_width(frame),
               frame->data,
               bits);
    }
    fflush(stdout);
}

#endif /* !DALI_HOST_BUILD */

/* ---------------------------------------------------------------------------
 * Command handlers
 *
 * Every handler drives the bus through the blocking scheduler helpers above, so
 * the whole section is device-only. The portable half of the CLI — tokenizing,
 * the verb table, argument validation, and response formatting — is in
 * dali_cli.c, which the host suite builds and exercises directly.
 * --------------------------------------------------------------------------*/
#ifndef DALI_HOST_BUILD

#ifndef DALI_HOST_BUILD
/* Diagnostic only; not for dev or main. */
extern void dali_diag_heap_print(void (*out)(const char *fmt, ...));
extern void dali_diag_rx_print(void (*out)(const char *fmt, ...));
extern int  dali_diag_rx_source(int which);
#endif
static void cmd_stats(void)
{
#ifndef DALI_HOST_BUILD
    dali_diag_heap_print(shell_printf);
    dali_diag_rx_print(shell_printf);
    uint32_t capture_dropped = 0u;
    bool capture_enabled = false;
    uint8_t capture_count =
        shell_capture_snapshot(NULL, 0u, &capture_dropped, &capture_enabled);

    shell_printf("RX overflow:      %" PRIu32 "\r\n", g_dali_stats.rx_overflow);
    shell_printf("TX retries:       %" PRIu32 "\r\n", g_dali_stats.tx_retries);
    shell_printf("Malformed frames: %" PRIu32 "\r\n", g_dali_stats.malformed_frames);
    shell_printf("Reply RX activity: %" PRIu32 "\r\n", g_dali_stats.reply_rx_activity);
    shell_printf("Reply timeouts:   %" PRIu32 "\r\n", g_dali_stats.reply_timeouts);
    shell_printf("RX ignored:       %" PRIu32 "\r\n", g_dali_stats.rx_ignored_outside_reply);
    shell_printf("  reply early/late: %" PRIu32 "/%" PRIu32 "\r\n",
                 g_dali_stats.rx_reply_early,
                 g_dali_stats.rx_reply_late);
    shell_printf("  reply superseded: %" PRIu32 "\r\n",
                 g_dali_stats.rx_reply_superseded);
    shell_printf("  event unroutable: %" PRIu32 ", no sub: %" PRIu32 "\r\n",
                 g_dali_stats.rx_event_unroutable,
                 g_dali_stats.rx_event_no_subscriber);
    shell_printf("  undecodable: %" PRIu32 ", unclassified: %" PRIu32 "\r\n",
                 g_dali_stats.rx_undecodable_ignored,
                 g_dali_stats.rx_ignored_unclassified);
    shell_printf("RX events routed: %" PRIu32 "\r\n", g_dali_stats.unsolicited_events_routed);
    shell_printf("Raw malformed:    %" PRIu32 "\r\n", g_dali_stats.raw_malformed);
    shell_printf("ISR overruns:     %" PRIu32 "\r\n", g_dali_stats.isr_overruns);
    shell_printf("Bus idle fails:   %" PRIu32 "\r\n", g_dali_stats.bus_idle_failures);
    shell_printf("TX deferred (RX): %" PRIu32 "\r\n", g_dali_stats.tx_deferred_rx);
    shell_printf("RX TX echo drop:  %" PRIu32 "\r\n", g_dali_stats.rx_self_echo_suppressed);
    shell_printf("RX settle drop:   %" PRIu32 "\r\n", g_dali_stats.rx_settle_suppressed);
    shell_printf("RX glitch drop:   %" PRIu32 "\r\n", g_dali_stats.rx_glitch_drops);
    shell_printf("Event queued:     %u\r\n", (unsigned)shell_event_queue_count_snapshot());
    shell_printf("Event dropped:    %" PRIu32 "\r\n", shell_event_queue_dropped_snapshot());
    shell_printf("Capture:          %s, %u queued, %" PRIu32 " dropped\r\n",
           capture_enabled ? "on" : "off",
           (unsigned)capture_count,
           capture_dropped);

    DaliSchedQueueStats q;
    if (dali_sched_queue_stats(&q) == DALI_OK) {
        shell_printf("Queue depth:      %u/%u (high-water %u)\r\n",
               (unsigned)q.depth, (unsigned)q.capacity, (unsigned)q.high_water);
        shell_printf("Queue admitted:   %" PRIu32 "\r\n", q.admitted);
        shell_printf("Queue dropped:    %" PRIu32 " full, %" PRIu32 " busy\r\n",
               q.rejected_full, q.rejected_busy);
    }
#endif
}

/*
 * A rejected submission is never retried by the scheduler, so `full`/`busy` are
 * commands that did not reach the bus. high-water at capacity means admission
 * came within one submission of failing even while both counters read zero.
 */
static void cmd_queue(const DaliCliTokens *t)
{
    if (t->count == 2u) {
        if (!dali_cli_has_subcommand(dali_cli_command_for_id(DALI_CLI_CMD_QUEUE),
                                     t->tok[1])) {
            dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_QUEUE));
            return;
        }
        dali_sched_reset_queue_stats();
    }

    DaliSchedQueueStats q;
    if (dali_sched_queue_stats(&q) != DALI_OK) {
        dali_cli_print_error(&s_out, "queue", DALI_ERR_INVALID);
        return;
    }
    shell_printf("depth %u/%u  high-water %u  admitted %" PRIu32
           "  dropped %" PRIu32 " full / %" PRIu32 " busy\r\n",
           (unsigned)q.depth, (unsigned)q.capacity, (unsigned)q.high_water,
           q.admitted, q.rejected_full, q.rejected_busy);
}

static void cmd_trace(const DaliCliTokens *t)
{
    if (!dali_cli_has_subcommand(dali_cli_command_for_id(DALI_CLI_CMD_TRACE),
                                 t->tok[1])) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_TRACE));
        return;
    }

    if (strcmp(t->tok[1], "on") == 0) {
        s_trace_enabled = true;
        shell_printf("trace on\r\n");
    } else if (strcmp(t->tok[1], "off") == 0) {
        s_trace_enabled = false;
        shell_printf("trace off\r\n");
    } else {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_TRACE));
    }
}

static void cmd_reset(void)
{
#ifndef DALI_HOST_BUILD
    DaliError err = shell_reset_sync();
    if (err != DALI_OK) {
        shell_printf("reset: ERR %s\r\n", shell_err(err));
        return;
    }

    shell_last_rx_reset();
    shell_inventory_reset();
    shell_events_reset();
    shell_switch_mappings_reset();
    shell_input_cache_reset();
    shell_sensor_value_cache_reset();
    shell_capture_reset();
    shell_printf("reset OK\r\n");
#else
    if (dali_sched_reset() == DALI_OK) {
        dali_sched_run();
        (void)dali_phy_reset();
    }
#endif
}

static void cmd_read(void)
{
#ifndef DALI_HOST_BUILD
    DaliFrame frame;
    uint32_t timestamp_us;
    uint32_t since_tx_us;
    bool has_since_tx;
    bool has_frame;

    taskENTER_CRITICAL(&s_diag_state_mux);
    frame        = s_last_rx_frame;
    timestamp_us = s_last_rx_timestamp_us;
    since_tx_us  = s_last_rx_since_tx_us;
    has_since_tx = s_last_rx_has_since_tx;
    has_frame    = s_has_last_rx_frame;
    taskEXIT_CRITICAL(&s_diag_state_mux);

    if (!has_frame) {
        shell_printf("read: no RX frame captured\r\n");
        return;
    }

    shell_print_frame("read: ", &frame);
    shell_printf("  timestamp: %" PRIu32 " us\r\n", timestamp_us);
    if (has_since_tx) {
        uint32_t tenths_ms = (since_tx_us + 50u) / 100u;
        shell_printf("  after TX:  %" PRIu32 ".%" PRIu32 " ms\r\n",
               tenths_ms / 10u,
               tenths_ms % 10u);
    }
#endif
}

static char shell_rxdebug_bucket(uint32_t interval_us)
{
    const uint32_t half_min = (DALI_HALF_BIT_US * 3u) / 4u;
    const uint32_t half_max = (DALI_HALF_BIT_US * 5u) / 4u;
    const uint32_t full_min = (DALI_BIT_US * 3u) / 4u;
    const uint32_t full_max = (DALI_BIT_US * 5u) / 4u;

    if (interval_us >= half_min && interval_us <= half_max) {
        return 'H';
    }
    if (interval_us >= full_min && interval_us <= full_max) {
        return 'F';
    }
    if (interval_us < half_min) {
        return '<';
    }
    if (interval_us > full_max) {
        return '>';
    }
    return '?';
}

static void cmd_rxdebug(void)
{
#ifndef DALI_HOST_BUILD
    DaliPhyRxDebugSnapshot snapshot;
    DaliError err = dali_phy_get_rx_debug(&snapshot);
    if (err != DALI_OK) {
        shell_printf("rxdebug: ERR %s\r\n", shell_err(err));
        return;
    }
    if (!snapshot.valid) {
        shell_printf("rxdebug: no malformed RX snapshot\r\n");
        return;
    }

    shell_printf("rxdebug: err=%d, intervals=%u, edges=%u\r\n",
           (int)snapshot.error,
           (unsigned)snapshot.interval_count,
           (unsigned)snapshot.edge_count);

    shell_printf("  edge levels:");
    for (uint8_t i = 0u; i < snapshot.edge_count; i++) {
        shell_printf(" %u", (unsigned)snapshot.edge_levels[i]);
    }
    shell_printf("\r\n");

    shell_printf("  intervals us (H=half, F=full):");
    for (uint8_t i = 0u; i < snapshot.interval_count; i++) {
        if ((i % 8u) == 0u) {
            shell_printf("\r\n    ");
        }
        shell_printf("%" PRIu32 "%c ", snapshot.intervals_us[i],
               shell_rxdebug_bucket(snapshot.intervals_us[i]));
    }
    shell_printf("\r\n");
#endif
}

static DaliError shell_send_no_reply(const DaliFrame *frame, bool send_twice)
{
    return shell_sched_sync(frame, false, 0u, send_twice, NULL);
}

static void shell_print_tx_result(const char *name, DaliError err)
{
    dali_cli_print_tx_result(&s_out, name, err);
}

/* A target that is not a single short address may be answered by several
 * devices at once, or acted on by several at once. Say so before the traffic. */
static void shell_warn_multi_target(const char *name, DaliTarget target, bool is_query)
{
    if (target.type == DALI_ADDR_SHORT) {
        return;
    }
    if (is_query) {
        shell_printf("%s: group/broadcast replies may collide on a real bus\r\n", name);
    } else {
        shell_printf("%s: group/broadcast target may affect multiple devices\r\n", name);
    }
}

static void cmd_level(const DaliCliTokens *t)
{
    DaliTarget target;
    DaliCliLevel level;

    if (!dali_cli_parse_target(t->tok[1], &target) ||
        !dali_cli_parse_level(t->tok[2], &level)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_LEVEL));
        return;
    }

    DaliFrame frame;
    /* MASK is not a level, so it never goes through the DAPC level builder. */
    DaliError err = level.is_mask
                  ? dali_control_build_dapc_mask(target, &frame)
                  : dali_control_build_dapc(target, level.level, &frame);
    if (err == DALI_OK) {
        err = shell_send_no_reply(&frame, false);
    }
    shell_print_tx_result(level.is_mask ? "mask" : "level", err);
}

static void cmd_mask(const DaliCliTokens *t)
{
    DaliTarget target;
    if (!dali_cli_parse_target(t->tok[1], &target)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_MASK));
        return;
    }

    DaliFrame frame;
    DaliError err = dali_control_build_dapc_mask(target, &frame);
    if (err == DALI_OK) {
        err = shell_send_no_reply(&frame, false);
    }
    shell_print_tx_result("mask", err);
}

typedef DaliError (*DiagTargetFrameBuilder)(DaliTarget target, DaliFrame *out);

static void cmd_target_frame(const DaliCliTokens *t,
                             DaliCliCommandId       id,
                             DiagTargetFrameBuilder builder)
{
    const DaliCliCommandSpec *spec = dali_cli_command_for_id(id);
    DaliTarget target;

    if (builder == NULL || !dali_cli_parse_target(t->tok[1], &target)) {
        dali_cli_print_usage(&s_out, spec);
        return;
    }

    DaliFrame frame;
    DaliError err = builder(target, &frame);
    if (err == DALI_OK) {
        err = shell_send_no_reply(&frame, false);
    }
    shell_print_tx_result(spec->name, err);
}

static void cmd_scene(const DaliCliTokens *t)
{
    DaliTarget target;
    uint8_t scene;

    if (!dali_cli_parse_target(t->tok[1], &target) ||
        !dali_cli_parse_u8(t->tok[2], DALI_MAX_SCENE, &scene)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_SCENE));
        return;
    }

    DaliFrame frame;
    DaliError err = dali_control_build_go_to_scene(target, scene, &frame);
    if (err == DALI_OK) {
        err = shell_send_no_reply(&frame, false);
    }
    shell_print_tx_result("scene", err);
}

/*
 * raw sends one frame; raw2 sends the same frame twice inside the 100 ms
 * send-twice window. Two manually typed raw commands cannot meet that deadline,
 * so a send-twice command entered that way is not the command the standard
 * describes — the scheduler's own expansion is the only way to get it right.
 */
static void cmd_raw(const DaliCliTokens *t, bool send_twice)
{
    DaliCliCommandId id = send_twice ? DALI_CLI_CMD_RAW2 : DALI_CLI_CMD_RAW;
    bool wait_reply = false;

    if (!send_twice && t->count == 4u) {
        if (strcmp(t->tok[3], "wait") != 0) {
            g_dali_stats.raw_malformed++;
            dali_cli_print_usage(&s_out, dali_cli_command_for_id(id));
            return;
        }
        wait_reply = true;
    }

    DaliFrame frame;
    if (!dali_cli_parse_raw_frame(t->tok[1], t->tok[2], &frame)) {
        g_dali_stats.raw_malformed++;
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(id));
        return;
    }

    /*
     * The escape hatch is not a way round the policy. `special`, `config`,
     * `address` and `restore apply` refuse these frames on a session without
     * DALI_SHELL_ALLOW_COMMISSION; spelling one in hex must not succeed where
     * its name is refused.
     */
    if (dali_cli_raw_frame_is_commissioning(&frame) &&
        !shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION,
                             send_twice ? "raw2 (commissioning frame)"
                                        : "raw (commissioning frame)")) {
        return;
    }

    DaliFrame reply = {0u, 0u};
    DaliError err = shell_sched_sync(&frame, wait_reply, 0u, send_twice,
                                    wait_reply ? &reply : NULL);
    if (wait_reply) {
        if (err == DALI_OK) {
            dali_cli_print_frame(&s_out, "RX: ", &reply);
        } else if (err == DALI_ERR_TIMEOUT) {
            shell_printf("RX: timeout\r\n");
        } else {
            shell_printf("TX/RX: ERR %s\r\n", shell_err(err));
        }
        return;
    }

    shell_print_tx_result("TX", err);
}

static void cmd_dtr(const DaliCliTokens *t)
{
    uint8_t reg;
    uint8_t value;

    if (!dali_cli_parse_u8(t->tok[1], (unsigned)DALI_DTR2, &reg) ||
        !dali_cli_parse_u8(t->tok[2], 255u, &value)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_DTR));
        return;
    }

    DaliFrame frame;
    DaliError err = dali_control_build_dtr((DaliDtrRegister)reg, value, &frame);
    if (err == DALI_OK) {
        err = shell_send_no_reply(&frame, false);
    }
    shell_print_tx_result("dtr", err);
}

static uint8_t shell_command_reply_retries_left(DaliCommandId id)
{
    return dali_command_response_retry_safe(id) ? 1u : 0u;
}

static DaliError shell_query_status(DaliTarget target, DaliFrame *reply)
{
    DaliFrame frame;
    DaliError err = dali_control_build_query_status(target, &frame);
    if (err != DALI_OK) {
        return err;
    }
    return shell_sched_sync(
        &frame,
        true,
        shell_command_reply_retries_left(DALI_CMD_QUERY_STATUS),
        false,
        reply);
}

static DaliError shell_query_u8(DaliTarget target,
                               DaliCommandId id,
                               uint8_t param,
                               uint8_t *out)
{
    if (out == NULL) {
        return DALI_ERR_INVALID;
    }

    DaliFrame frame;
    DaliFrame reply = {0u, 0u};
    DaliError err = dali_control_build_query(target, id, param, &frame);
    if (err != DALI_OK) {
        return err;
    }

    err = shell_sched_sync(&frame,
                          true,
                          shell_command_reply_retries_left(id),
                          false,
                          &reply);
    if (err != DALI_OK) {
        return err;
    }
    if (reply.bit_length != DALI_BACKWARD_FRAME_BITS) {
        return DALI_ERR_MALFORMED;
    }

    *out = (uint8_t)(reply.data & 0xFFu);
    return DALI_OK;
}

static void cmd_status(const DaliCliTokens *t)
{
    DaliTarget target;
    DaliFrame reply = {0u, 0u};

    if (!dali_cli_parse_target(t->tok[1], &target)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_STATUS));
        return;
    }
    shell_warn_multi_target("status", target, true);

    DaliError err = shell_query_status(target, &reply);
    if (err == DALI_OK) {
        dali_cli_print_response(&s_out, "status", DALI_RESP_STATUS, &reply);
    } else {
        dali_cli_print_error(&s_out, "status", err);
    }
}

static void cmd_query(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_QUERY);
    DaliTarget target;

    if (!dali_cli_parse_target(t->tok[1], &target)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    /* `query <target>` on its own is the status shorthand. */
    if (t->count == 2u) {
        cmd_status(t);
        return;
    }

    const DaliCliGearCommand *spec = dali_cli_query_find(t->tok[2]);
    if (spec == NULL) {
        shell_printf("query: unknown query '%s'\r\n", t->tok[2]);
        shell_printf("use 'list query'\r\n");
        return;
    }

    uint8_t param = 0u;
    if (spec->needs_param) {
        if (t->count != 4u ||
            !dali_cli_parse_u8(t->tok[3], spec->max_param, &param)) {
            shell_printf("usage: query " DALI_CLI_TARGET_ARG " %s <0-%u>\r\n",
                   spec->name, (unsigned)spec->max_param);
            return;
        }
    } else if (t->count != 3u) {
        shell_printf("usage: query " DALI_CLI_TARGET_ARG " %s\r\n", spec->name);
        return;
    }

    shell_warn_multi_target("query", target, true);

    const DaliCommandInfo *cmd = dali_command_lookup(spec->id);
    DaliFrame frame;
    DaliFrame reply = {0u, 0u};
    DaliError err = dali_control_build_query(target, spec->id, param, &frame);
    if (err == DALI_OK) {
        err = shell_sched_sync(&frame,
                              true,
                              shell_command_reply_retries_left(spec->id),
                              false,
                              &reply);
    }
    if (err == DALI_OK) {
        dali_cli_print_response(&s_out, spec->name,
                                cmd != NULL ? cmd->response_kind : DALI_RESP_UINT8,
                                &reply);
    } else {
        dali_cli_print_error(&s_out, spec->name, err);
    }
}

/*
 * INITIALISE, PROGRAM SHORT ADDRESS and VERIFY SHORT ADDRESS all carry a short
 * address as data, in the encoded form (a << 1) | 1. A plain address typed into
 * any of them is a well-formed frame naming a different fixture, and nothing
 * downstream can reject it.
 *
 * `special` is the verb that puts a literal frame on the bus, so the parameter
 * stays the raw byte -- converting it would make the one verb whose whole
 * promise is "send exactly this" send something else. The frame goes out
 * either way; these lines say what it means, so a misread parameter surfaces
 * on the line that caused it rather than at the next `scan`. `address a<N> set
 * a<M>` is the spelling that takes plain addresses and refuses.
 */
static void shell_special_encoding_hint(uint8_t param)
{
    /* Only when the operator plausibly typed an address where the encoded byte
     * belongs. Above 63 there is no address to suggest. */
    if (param <= DALI_MAX_SHORT_ADDRESS) {
        shell_printf("special: a%u encodes as %u\r\n",
                     (unsigned)param,
                     (unsigned)dali_commissioning_encode_short_address(param));
    }
}

static void shell_special_explain_param(DaliCommandId id, uint8_t param)
{
    uint8_t    decoded = 0u;
    const bool decodes =
        dali_commissioning_decode_short_address(param, &decoded) == DALI_OK;

    if (id == DALI_CMD_INITIALISE) {
        /*
         * Here 0 and 0xFF are selections rather than addresses, and 0 is the
         * costly one to get wrong: typed as though it meant a0, it opens the
         * addressing window on every piece of gear on the bus.
         */
        if (param == 0u) {
            shell_printf("special: 0 opens the window for every control gear "
                         "on the bus, not a0 -- a0 is 1\r\n");
        } else if (param == DALI_INITIALISE_UNADDRESSED_PARAM) {
            shell_printf("special: 255 opens the window for gear with no short "
                         "address\r\n");
        } else if (decodes) {
            shell_printf("special: %u opens the window for a%u only\r\n",
                         (unsigned)param, (unsigned)decoded);
        } else {
            shell_printf("special: %u selects nothing -- 0 is every gear, 255 "
                         "is unaddressed gear, anything else is an encoded "
                         "short address\r\n", (unsigned)param);
            shell_special_encoding_hint(param);
        }
        return;
    }

    /* PROGRAM and VERIFY SHORT ADDRESS. */
    if (param == DALI_COMMISSIONING_NO_SHORT_ADDRESS) {
        shell_printf("special: %u is the 'no short address' value\r\n",
                     (unsigned)param);
    } else if (decodes) {
        shell_printf("special: %u is the encoded form of a%u\r\n",
                     (unsigned)param, (unsigned)decoded);
    } else {
        shell_printf("special: %u is not a valid encoded short address\r\n",
                     (unsigned)param);
        shell_special_encoding_hint(param);
    }
}

static void cmd_special(const DaliCliTokens *t)
{
    const DaliCliGearCommand *spec = dali_cli_special_find(t->tok[1]);
    if (spec == NULL) {
        shell_printf("special: unknown command '%s'\r\n", t->tok[1]);
        shell_printf("use 'list special'\r\n");
        return;
    }

    /*
     * The verb is permitted while nine of its names are not: sent alone the
     * addressing primitives are at best inert and at worst destroy the
     * addressing of every device on the bus, and RANDOMISE cannot be undone.
     * A session without DALI_SHELL_ALLOW_COMMISSION reaches them only through
     * `commission`, which sequences and checks them.
     */
    if (dali_cli_special_is_commissioning(spec->id) &&
        !shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION, spec->name)) {
        return;
    }

    uint8_t param = 0u;
    if (spec->needs_param) {
        if (t->count != 3u ||
            !dali_cli_parse_u8(t->tok[2], spec->max_param, &param)) {
            shell_printf("usage: special %s <0-%u>\r\n",
                   spec->name, (unsigned)spec->max_param);
            return;
        }
    } else if (t->count != 2u) {
        shell_printf("usage: special %s\r\n", spec->name);
        return;
    }

    if (spec->id == DALI_CMD_INITIALISE ||
        spec->id == DALI_CMD_PROGRAM_SHORT_ADDRESS ||
        spec->id == DALI_CMD_VERIFY_SHORT_ADDRESS) {
        shell_special_explain_param(spec->id, param);
    }

    const DaliCommandInfo *cmd = dali_command_lookup(spec->id);
    if (cmd == NULL || cmd->frame_kind != DALI_CMD_FRAME_SPECIAL) {
        dali_cli_print_error(&s_out, spec->name, DALI_ERR_INVALID);
        return;
    }

    DaliFrame frame;
    DaliFrame reply = {0u, 0u};
    bool needs_reply = cmd->response_kind != DALI_RESP_NONE;
    DaliError err = dali_build_special(spec->id, param, &frame);
    if (err == DALI_OK) {
        err = shell_sched_sync(&frame,
                              needs_reply,
                              needs_reply
                                  ? shell_command_reply_retries_left(spec->id)
                                  : 0u,
                              cmd->send_twice,
                              needs_reply ? &reply : NULL);
    }

    if (err == DALI_OK && needs_reply) {
        dali_cli_print_response(&s_out, spec->name, cmd->response_kind, &reply);
    } else if (err == DALI_OK) {
        shell_printf("%s: OK\r\n", spec->name);
    } else {
        dali_cli_print_error(&s_out, spec->name, err);
    }
}

/*
 * Policy and target checks shared by `config` and `config-dtr0`.
 *
 * The two verbs spell the same command with a different way of loading DTR0, so
 * a check applied to only one of them is a hole rather than a difference: with
 * DTR0 already holding 0xFF, `config <t> set-short-address-dtr0` de-addresses
 * exactly as `config-dtr0 <t> set-short-address-dtr0 255` does.
 */
static bool shell_config_allowed(const char *verb,
                                 const DaliCliGearCommand *spec,
                                 DaliTarget target)
{
    if (dali_cli_config_is_commissioning(spec->id) &&
        !shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION, spec->name)) {
        return false;
    }
    if (target.type == DALI_ADDR_BROADCAST &&
        dali_cli_config_rejects_broadcast(spec->id)) {
        shell_printf("%s: %s\r\n", verb, DALI_CLI_MSG_NO_BROADCAST_GROUP);
        return false;
    }
    return true;
}

/*
 * Tell the integration what a config verb just put on the bus, so a cache it
 * keeps of device state does not go on asserting what was true before.
 * See DaliShellHooks::config_applied.
 */
static void shell_notify_config_applied(DaliTarget target,
                                        DaliCommandId id,
                                        uint8_t param)
{
    if (s_session.hooks.config_applied != NULL) {
        s_session.hooks.config_applied(s_session.hooks.ctx, target, id, param);
    }
}

static void cmd_config(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_CONFIG);
    DaliTarget target;

    if (!dali_cli_parse_target(t->tok[1], &target)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    const DaliCliGearCommand *spec = dali_cli_config_find(t->tok[2]);
    if (spec == NULL) {
        shell_printf("config: unknown config '%s'\r\n", t->tok[2]);
        shell_printf("use 'list config'\r\n");
        return;
    }

    if (!shell_config_allowed("config", spec, target)) {
        return;
    }

    uint8_t param = 0u;
    if (spec->needs_param) {
        if (t->count != 4u ||
            !dali_cli_parse_u8(t->tok[3], spec->max_param, &param)) {
            shell_printf("usage: config " DALI_CLI_TARGET_ARG " %s <0-%u>\r\n",
                   spec->name, (unsigned)spec->max_param);
            return;
        }
    } else if (t->count != 3u) {
        shell_printf("usage: config " DALI_CLI_TARGET_ARG " %s\r\n", spec->name);
        return;
    }

    shell_warn_multi_target("config", target, false);
    if (spec->uses_dtr0) {
        shell_printf("config: using current DTR0 value; use config-dtr0 to set it atomically\r\n");
    }

    DaliFrame frame;
    DaliError err = dali_control_build_config(target, spec->id, param, &frame);
    const DaliCommandInfo *cmd = dali_command_lookup(spec->id);
    if (err == DALI_OK && cmd != NULL) {
        err = shell_send_no_reply(&frame, cmd->send_twice);
        if (err == DALI_OK) {
            shell_notify_config_applied(target, spec->id, param);
        }
    }
    shell_print_tx_result(spec->name, err);
}

/*
 * Report a sequence outcome, naming the step that ended it. Which step failed
 * is the difference between "nothing happened" and "the DTR was written but the
 * command that consumes it was not", so it is never folded into a bare error.
 */
static void shell_print_sequence_result(const char *name,
                                       DaliError err,
                                       const DaliSequenceResult *result)
{
    if (err == DALI_OK) {
        shell_printf("%s: OK\r\n", name);
        return;
    }
    if (result != NULL && result->failed_step != DALI_SEQUENCE_NO_FAILED_STEP) {
        shell_printf("%s: ERR %s at sequence step %u\r\n",
               name, shell_err(err), (unsigned)result->failed_step);
        return;
    }
    dali_cli_print_error(&s_out, name, err);
}

static void cmd_config_dtr0(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_CONFIG_DTR0);
    DaliTarget target;

    if (!dali_cli_parse_target(t->tok[1], &target)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    const DaliCliGearCommand *spec = dali_cli_config_find(t->tok[2]);
    if (spec == NULL) {
        shell_printf("config-dtr0: unknown config '%s'\r\n", t->tok[2]);
        shell_printf("use 'list config'\r\n");
        return;
    }
    if (!spec->uses_dtr0 || !dali_control_config_uses_dtr0(spec->id)) {
        shell_printf("config-dtr0: '%s' does not consume DTR0\r\n", spec->name);
        return;
    }

    if (!shell_config_allowed("config-dtr0", spec, target)) {
        return;
    }

    uint8_t dtr0_value = 0u;
    if (!dali_cli_parse_u8(t->tok[3], 255u, &dtr0_value)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    uint8_t param = 0u;
    if (spec->needs_param) {
        if (t->count != 5u ||
            !dali_cli_parse_u8(t->tok[4], spec->max_param, &param)) {
            shell_printf("usage: config-dtr0 " DALI_CLI_TARGET_ARG " %s <0-255> <0-%u>\r\n",
                   spec->name, (unsigned)spec->max_param);
            return;
        }
    } else if (t->count != 4u) {
        shell_printf("usage: config-dtr0 " DALI_CLI_TARGET_ARG " %s <0-255>\r\n",
               spec->name);
        return;
    }

    shell_warn_multi_target("config-dtr0", target, false);

    const DaliCommandInfo *cmd = dali_command_lookup(spec->id);
    DaliFrame dtr_frame;
    DaliFrame config_frame;
    DaliError err = dali_control_build_dtr(DALI_DTR0, dtr0_value, &dtr_frame);
    if (err == DALI_OK) {
        err = dali_control_build_config(target, spec->id, param, &config_frame);
    }
    if (err == DALI_OK && cmd == NULL) {
        err = DALI_ERR_INVALID;
    }
    if (err != DALI_OK) {
        shell_print_tx_result(spec->name, err);
        return;
    }

    DaliSequence seq = {
        .steps = {
            { .frame = dtr_frame },
            { .frame = config_frame, .send_twice = cmd->send_twice },
        },
        .step_count = 2u,
    };

    DaliSequenceResult seq_result;
    err = shell_sched_sequence_sync(&seq, &seq_result);
    if (err == DALI_OK) {
        shell_notify_config_applied(target, spec->id, param);
    }
    shell_print_sequence_result(spec->name, err, &seq_result);
}

/* ---------------------------------------------------------------------------
 * `address` — the checked way to change what one gear answers to
 *
 * DALI addresses gear three ways: one short address, up to sixteen group
 * addresses, and broadcast. This verb changes the first two for a single unit,
 * and every argument it takes is written the way a target is — `a13`, `g1` —
 * so the prefix says which kind of address is meant, and `address a5 add a13`
 * is a refusal rather than a surprise.
 *
 * It sits above `config` and `config-dtr0` the way `commission` sits above the
 * addressing specials, and for the same reason: the frames are the easy part.
 * `config-dtr0 a5 set-short-address-dtr0 27` is one line that re-addresses a
 * fixture, but 27 is the *encoded* form of a13 ((a << 1) | 1), the destination
 * may already be occupied, and a config command's unacknowledged write says
 * nothing about whether the gear took it. Doing that safely is the sequence the
 * documentation asks operators to type by hand: probe the destination, send,
 * scan, identify. This verb runs it, and refuses rather than guessing when the
 * bus does not answer clearly.
 *
 * The raw spellings stay exactly as they were. `config-dtr0` still takes the
 * literal DTR0 byte for every name it accepts, this one included — a verb whose
 * argument meant something different for a single command would break the only
 * thing that verb promises.
 * --------------------------------------------------------------------------*/

/*
 * Whether a short address is occupied, as a three-way answer.
 *
 * The third arm is the one that matters. DALI_ERR_RX_ACTIVITY means something
 * did drive the reply window and could not be decoded — gear whose replies
 * collided, which is exactly what two units sharing an address look like. A
 * two-way present/absent reading would fold that into "free" and move a third
 * unit onto the pile.
 */
typedef enum {
    SHELL_PRESENCE_ABSENT = 0,
    SHELL_PRESENCE_PRESENT,
    SHELL_PRESENCE_UNKNOWN,
} ShellPresence;

static ShellPresence shell_address_presence(uint8_t addr, DaliError *err_out)
{
    DaliTarget target = { .type = DALI_ADDR_SHORT, .address = addr };
    DaliFrame  reply  = {0u, 0u};

    DaliError err = shell_query_status(target, &reply);
    if (err_out != NULL) {
        *err_out = err;
    }

    if (err == DALI_OK) {
        return SHELL_PRESENCE_PRESENT;
    }
    if (err == DALI_ERR_TIMEOUT) {
        return SHELL_PRESENCE_ABSENT;
    }
    return SHELL_PRESENCE_UNKNOWN;
}

/*
 * Whether anything on the bus has no short address, as a broadcast question.
 *
 * This is the only positive evidence a de-address leaves behind. Silence at the
 * address that was cleared says the gear stopped answering there, which is also
 * what a driver that lost power says; QUERY MISSING SHORT ADDRESS asks the
 * other side of it — is there now a unit alive and unaddressed.
 *
 * The three-way reading is not shell_address_presence()'s. For a YES/NO query
 * NO is silence, so nothing that would answer "no, I have an address" drives
 * the reply window at all: any activity there is a YES. That makes undecodable
 * activity unambiguous rather than uncertain — several units answering YES at
 * once — and it is the expected reading after clearing a contested address,
 * where the collision that made the address unreadable becomes the evidence
 * that more than one unit was on it. `err_out` distinguishes the two YES arms
 * for a caller that wants to say "more than one".
 */
typedef enum {
    SHELL_UNADDRESSED_NONE = 0,    /* silence: every unit holds a short address */
    SHELL_UNADDRESSED_SOME,        /* at least one unit reports none            */
    SHELL_UNADDRESSED_UNREADABLE,  /* a decoded non-YES byte, or a bus error    */
} ShellUnaddressed;

static ShellUnaddressed shell_unaddressed_probe(DaliError *err_out)
{
    DaliTarget bcast = { .type = DALI_ADDR_BROADCAST, .address = 0u };
    uint8_t    reply = 0u;

    DaliError err = shell_query_u8(bcast, DALI_CMD_QUERY_MISSING_SHORT_ADDRESS,
                                   0u, &reply);
    if (err_out != NULL) {
        *err_out = err;
    }

    if (err == DALI_OK) {
        /* A decoded byte that is not 0xFF is malformed traffic, not an answer,
         * exactly as it is for COMPARE. */
        return dali_is_yes(reply) ? SHELL_UNADDRESSED_SOME
                                  : SHELL_UNADDRESSED_UNREADABLE;
    }
    if (err == DALI_ERR_TIMEOUT) {
        return SHELL_UNADDRESSED_NONE;
    }
    if (err == DALI_ERR_RX_ACTIVITY) {
        return SHELL_UNADDRESSED_SOME;
    }
    return SHELL_UNADDRESSED_UNREADABLE;
}

/* Both group-membership bytes as one 16-bit mask, bit g set for group g. */
static DaliError shell_address_read_groups(uint8_t addr, uint16_t *mask_out)
{
    DaliTarget target = { .type = DALI_ADDR_SHORT, .address = addr };
    uint8_t    low    = 0u;
    uint8_t    high   = 0u;

    DaliError err = shell_query_u8(target, DALI_CMD_QUERY_GROUPS_0_7, 0u, &low);
    if (err == DALI_OK) {
        err = shell_query_u8(target, DALI_CMD_QUERY_GROUPS_8_15, 0u, &high);
    }
    if (err == DALI_OK && mask_out != NULL) {
        *mask_out = (uint16_t)((uint16_t)low | (uint16_t)((uint16_t)high << 8u));
    }
    return err;
}

static void shell_address_print_groups(uint8_t addr, uint16_t mask)
{
    shell_printf("address: a%u is in", (unsigned)addr);
    if (mask == 0u) {
        shell_printf(" no groups\r\n");
        return;
    }
    for (uint8_t g = 0u; g < DALI_GROUP_COUNT; g++) {
        if ((mask & (uint16_t)(1u << g)) != 0u) {
            shell_printf(" g%u", (unsigned)g);
        }
    }
    shell_printf("\r\n");
}

/* Longest clause either formatter below writes, including the NUL. */
#define SHELL_WRITE_NOTE_MAX 96u

/*
 * Why dali_restore_write_short_address() sent no pair, as a clause for the
 * caller's own line: "DTR0 did not load: a5 read back 0x0B, not 0x05".
 */
static const char *shell_write_refusal(char *buf, size_t cap, const char *prefix,
                                       uint8_t from,
                                       const DaliRestoreWriteResult *write)
{
    switch (write->outcome) {
        case DALI_RESTORE_WRITE_DTR0_MISMATCH:
            snprintf(buf, cap, "DTR0 did not load: %s%u read back 0x%02X, not 0x%02X",
                     prefix, (unsigned)from, (unsigned)write->last_read,
                     (unsigned)write->dtr0);
            break;
        case DALI_RESTORE_WRITE_DTR0_SILENT:
            snprintf(buf, cap, "DTR0 could not be checked: %s%u did not answer "
                     "the read-back", prefix, (unsigned)from);
            break;
        default:
            snprintf(buf, cap, "DTR0 could not be checked: the read-back at %s%u "
                     "was unreadable (%s)", prefix, (unsigned)from,
                     shell_err(write->last_error));
            break;
    }
    return buf;
}

/*
 * The first read-back of a write that needed a second load. It is the direct
 * evidence of a unit missing a DTR0 load, so it gets a line even when the
 * second load worked.
 */
static const char *shell_write_reload_note(char *buf, size_t cap,
                                           const char *prefix, uint8_t from,
                                           const DaliRestoreWriteResult *write)
{
    if (write->first_error == DALI_OK) {
        snprintf(buf, cap, "DTR0 needed a second load: %s%u first read back 0x%02X",
                 prefix, (unsigned)from, (unsigned)write->first_read);
    } else {
        snprintf(buf, cap, "DTR0 needed a second load: the first read-back at "
                 "%s%u failed (%s)", prefix, (unsigned)from,
                 shell_err(write->first_error));
    }
    return buf;
}

/*
 * The write every `address` arm shares. DTR0 is read back from the unit before
 * the SET SHORT ADDRESS pair goes out, because a unit that missed the load
 * would take whatever DTR0 held -- see dali_restore_write_short_address().
 * `contested` lets a clear of units sharing an address go out without the
 * read-back their collision garbles.
 *
 * Prints anything but the plain case, and returns true when the pair was sent,
 * which is when the caller goes on to read the result back.
 */
static bool shell_address_write(DaliSnapshotSpace space, uint8_t from,
                                uint8_t to, bool contested)
{
    const bool  gear   = (space == DALI_SNAPSHOT_SPACE_GEAR);
    const char *prefix = gear ? "a" : "d";
    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliRestoreWriteResult write;
    char note[SHELL_WRITE_NOTE_MAX];

    DaliError err = dali_restore_write_short_address(&transport, space, from, to,
                                                     contested, &write);
    if (err != DALI_OK) {
        if (write.pair_attempted) {
            shell_printf("address: %s while SET SHORT ADDRESS went out; run '%s' "
                         "before sending anything else\r\n", shell_err(err),
                         gear ? "scan" : "discover");
        } else {
            shell_printf("address: %s before SET SHORT ADDRESS; nothing moved\r\n",
                         shell_err(err));
        }
        return false;
    }
    if (!dali_restore_write_was_sent(write.outcome)) {
        shell_printf("address: %s; nothing further sent\r\n",
                     shell_write_refusal(note, sizeof(note), prefix, from, &write));
        return false;
    }
    if (write.outcome == DALI_RESTORE_WRITE_SENT_UNVERIFIED) {
        shell_printf("address: the DTR0 read-back at %s%u collided, as units "
                     "sharing an address answer; sent without it\r\n",
                     prefix, (unsigned)from);
    } else if (write.loads > 1u) {
        shell_printf("address: %s\r\n",
                     shell_write_reload_note(note, sizeof(note), prefix, from,
                                             &write));
    }
    return true;
}

static void shell_address_set(uint8_t from, uint8_t to)
{
    if (from == to) {
        shell_printf("address: a%u already answers a%u; nothing sent\r\n",
                     (unsigned)from, (unsigned)to);
        return;
    }

    DaliError err = DALI_OK;

    /*
     * The destination must be empty first. Two pieces of gear on one short
     * address is the contested state nothing on the bus can separate remotely,
     * so this probe is most of why the verb exists.
     */
    ShellPresence dest = shell_address_presence(to, &err);
    if (dest == SHELL_PRESENCE_PRESENT) {
        shell_printf("address: a%u already answers; refusing to move a%u onto it\r\n",
                     (unsigned)to, (unsigned)from);
        return;
    }
    if (dest == SHELL_PRESENCE_UNKNOWN) {
        shell_printf("address: cannot tell whether a%u is free (%s); nothing sent\r\n",
                     (unsigned)to, shell_err(err));
        return;
    }

    /* And there must be something at the source to move. */
    ShellPresence src = shell_address_presence(from, &err);
    if (src == SHELL_PRESENCE_ABSENT) {
        shell_printf("address: a%u does not answer; nothing to re-address\r\n",
                     (unsigned)from);
        return;
    }
    if (src == SHELL_PRESENCE_UNKNOWN) {
        shell_printf("address: cannot tell what is at a%u (%s); nothing sent\r\n",
                     (unsigned)from, shell_err(err));
        return;
    }

    /*
     * The encoding is named in the output, because the gear is about to stop
     * answering the address that would let anyone ask it what happened.
     */
    shell_printf("address: a%u -> a%u (DTR0=%u)\r\n",
                 (unsigned)from, (unsigned)to,
                 (unsigned)dali_commissioning_encode_short_address(to));

    if (!shell_address_write(DALI_SNAPSHOT_SPACE_GEAR, from, to, false)) {
        return;
    }

    /*
     * Confirm both ends before anything is told the move happened. A cache
     * pointed at an address the gear did not actually take is worse than a
     * cache dropped, so an unconfirmed move reports and calls no hook.
     */
    DaliError     dest_err = DALI_OK;
    ShellPresence now_to   = shell_address_presence(to, &dest_err);
    if (now_to == SHELL_PRESENCE_ABSENT) {
        /* Whether the gear stayed is the difference between a write that did
         * nothing and gear gone to an address nobody chose. */
        DaliError     stay_err = DALI_OK;
        ShellPresence stayed   = shell_address_presence(from, &stay_err);
        if (stayed == SHELL_PRESENCE_PRESENT) {
            shell_printf("address: a%u does not answer after the write, and a%u "
                         "still does -- the gear did not move\r\n",
                         (unsigned)to, (unsigned)from);
        } else if (stayed == SHELL_PRESENCE_ABSENT) {
            shell_printf("address: neither a%u nor a%u answers after the write "
                         "-- run 'scan' to find the gear\r\n",
                         (unsigned)to, (unsigned)from);
        } else {
            shell_printf("address: a%u does not answer after the write, and "
                         "whether a%u still does is unreadable (%s); run "
                         "'scan'\r\n", (unsigned)to, (unsigned)from,
                         shell_err(stay_err));
        }
        return;
    }
    if (now_to != SHELL_PRESENCE_PRESENT) {
        shell_printf("address: whether a%u answers after the write is unreadable "
                     "(%s); run 'scan' -- the gear may still be at a%u\r\n",
                     (unsigned)to, shell_err(dest_err), (unsigned)from);
        return;
    }

    DaliError     src_err  = DALI_OK;
    ShellPresence now_from = shell_address_presence(from, &src_err);
    if (now_from == SHELL_PRESENCE_PRESENT) {
        shell_printf("address: a%u still answers as well; two units may now "
                     "share an address -- run 'scan' before sending anything "
                     "else\r\n", (unsigned)from);
        return;
    }
    if (now_from != SHELL_PRESENCE_ABSENT) {
        shell_printf("address: a%u answers a%u, but whether a%u went silent is "
                     "unreadable (%s); run 'scan'\r\n",
                     (unsigned)to, (unsigned)to, (unsigned)from,
                     shell_err(src_err));
        return;
    }

    shell_printf("address: a%u confirmed, a%u silent\r\n",
                 (unsigned)to, (unsigned)from);

    if (s_session.hooks.short_address_moved != NULL) {
        s_session.hooks.short_address_moved(s_session.hooks.ctx, from, to);
    }
}

/*
 * Whether the stored backup could put this gear back on this address.
 *
 * Declared here and defined with the backup verb, because the snapshot the
 * answer comes from is that verb's. `clear` needs it for one line, and that
 * line is the difference between an operation the operator can undo and one
 * they cannot: an entry anchored by an identification number survives the
 * de-address, so `restore` can walk the unit back onto this address once
 * something has given it an address to be walked from.
 */
static bool shell_backup_can_restore(DaliSnapshotSpace space, uint8_t addr);

/*
 * `clear` — give the address back, and say what that costs
 *
 * The frames are `set`'s, with DTR0 holding the "no short address" value
 * instead of an encoded destination. Everything else about the two arms
 * differs, because the post-condition does.
 *
 * `set` can prove its result: the destination answering is the gear saying it
 * took the write. Nothing answers for an unaddressed unit, so the direct
 * observation here — silence at the subject — is also what a driver that lost
 * power looks like. shell_unaddressed_probe() supplies the other half, and the
 * verb reports which of the two it can actually show.
 *
 * The presence reading inverts as well. For `set`, undecodable activity is a
 * refusal: it cannot tell whether the destination is free. For `clear` it is
 * the main reason the verb exists — two units on one address, which nothing on
 * the bus can separate while they share it, but which a de-address frees
 * together for `commission unaddressed` to separate by random address after.
 */
static void shell_address_clear(uint8_t addr)
{
    DaliError     err     = DALI_OK;
    ShellPresence subject = shell_address_presence(addr, &err);

    if (subject == SHELL_PRESENCE_ABSENT) {
        shell_printf("address: a%u does not answer; nothing to clear\r\n",
                     (unsigned)addr);
        return;
    }

    const bool contested = (subject == SHELL_PRESENCE_UNKNOWN);
    if (contested) {
        shell_printf("address: a%u answers undecodably (%s) -- gear sharing one "
                     "short address is the expected cause\r\n",
                     (unsigned)addr, shell_err(err));
        shell_printf("address: clearing frees every unit on a%u at once. No "
                     "backup holds them -- nothing could read an identity "
                     "through the collision -- so they come back only where "
                     "'commission unaddressed' puts them\r\n",
                     (unsigned)addr);
    } else if (shell_backup_can_restore(DALI_SNAPSHOT_SPACE_GEAR, addr)) {
        shell_printf("address: the stored backup has an anchored entry for a%u, "
                     "so 'restore apply' can put this unit back after it is "
                     "re-addressed\r\n", (unsigned)addr);
    } else {
        shell_printf("address: no anchored backup entry for a%u -- once cleared, "
                     "nothing records that this unit belongs here\r\n",
                     (unsigned)addr);
    }

    /*
     * Sampled before the write, because the answer is only conclusive as a
     * change. A bus that already has unaddressed gear on it answers this the
     * same way before and after, and the verb says so rather than claiming a
     * confirmation it did not get.
     */
    const ShellUnaddressed before = shell_unaddressed_probe(NULL);

    /*
     * DTR0 carries the literal "no short address" value. This is the one place
     * the DTR0 byte for SET SHORT ADDRESS is not an encoded address, and the
     * write passes it through as it is -- encoding 255 would write a different
     * address rather than none. The read-back matters most here: a unit that
     * missed this load would not be cleared but moved, to whatever DTR0 held.
     */
    shell_printf("address: a%u -> unaddressed (DTR0=%u)\r\n",
                 (unsigned)addr,
                 (unsigned)DALI_COMMISSIONING_NO_SHORT_ADDRESS);

    if (!shell_address_write(DALI_SNAPSHOT_SPACE_GEAR, addr,
                             DALI_COMMISSIONING_NO_SHORT_ADDRESS, contested)) {
        return;
    }

    DaliError     now_err = DALI_OK;
    ShellPresence now     = shell_address_presence(addr, &now_err);

    if (now == SHELL_PRESENCE_PRESENT) {
        if (contested) {
            /* Decodable where it was undecodable is partial progress, not a
             * failure: one unit took the write and at least one did not. */
            shell_printf("address: a%u still answers, but decodably now -- one "
                         "unit took the clear and another did not. Repeat the "
                         "clear, then run 'scan'\r\n", (unsigned)addr);
        } else {
            shell_printf("address: a%u still answers; the clear did not take -- "
                         "run 'scan'\r\n", (unsigned)addr);
        }
        return;
    }
    if (now != SHELL_PRESENCE_ABSENT) {
        shell_printf("address: whether a%u went silent is unreadable (%s); run "
                     "'scan'\r\n", (unsigned)addr, shell_err(now_err));
        return;
    }

    /* a<addr> is silent. What that silence means is the remaining question. */
    DaliError              after_err = DALI_OK;
    const ShellUnaddressed after     = shell_unaddressed_probe(&after_err);

    if (after == SHELL_UNADDRESSED_NONE) {
        shell_printf("address: a%u is silent, but nothing on the bus reports a "
                     "missing short address -- the gear may have dropped off "
                     "rather than been cleared; run 'scan'\r\n",
                     (unsigned)addr);
    } else if (after == SHELL_UNADDRESSED_UNREADABLE) {
        shell_printf("address: a%u is silent, but the missing-address check is "
                     "unreadable (%s); run 'scan'\r\n",
                     (unsigned)addr, shell_err(after_err));
    } else if (before == SHELL_UNADDRESSED_NONE) {
        shell_printf("address: a%u cleared -- %s now reports no short address\r\n",
                     (unsigned)addr,
                     after_err == DALI_ERR_RX_ACTIVITY ? "more than one unit"
                                                       : "gear on the bus");
    } else if (before == SHELL_UNADDRESSED_SOME) {
        shell_printf("address: a%u is silent. The bus already had unaddressed "
                     "gear before this, so the missing-address check cannot "
                     "single a%u out\r\n", (unsigned)addr, (unsigned)addr);
    } else {
        shell_printf("address: a%u is silent and the bus reports unaddressed "
                     "gear, but the same check before the write was unreadable, "
                     "so nothing can attribute the difference to a%u\r\n",
                     (unsigned)addr, (unsigned)addr);
    }

    if (contested) {
        shell_printf("address: run 'commission unaddressed' to give them "
                     "distinct addresses, then 'identify' to see which fixture "
                     "is which\r\n");
    } else {
        shell_printf("address: run 'commission unaddressed' to give it an "
                     "address again\r\n");
    }

    /*
     * Called on silence rather than on a proven clear. Whichever of the two
     * happened, nothing answers a<addr> now, and every cache keyed by it is
     * stale either way.
     */
    if (s_session.hooks.short_address_cleared != NULL) {
        s_session.hooks.short_address_cleared(s_session.hooks.ctx, addr);
    }
}

static void shell_address_group(uint8_t addr, bool add, uint8_t group)
{
    const DaliCommandId    id   = add ? DALI_CMD_ADD_TO_GROUP
                                      : DALI_CMD_REMOVE_FROM_GROUP;
    const DaliCommandInfo *cmd  = dali_command_lookup(id);
    const char            *verb = add ? "add" : "remove";
    DaliTarget target = { .type = DALI_ADDR_SHORT, .address = addr };

    DaliFrame frame;
    DaliError err = dali_control_build_config(target, id, group, &frame);
    if (err == DALI_OK && cmd == NULL) {
        err = DALI_ERR_INVALID;
    }
    if (err == DALI_OK) {
        err = shell_send_no_reply(&frame, cmd->send_twice);
    }
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, "address", err);
        return;
    }

    shell_notify_config_applied(target, id, group);

    /*
     * Read the membership back out of the gear rather than reporting what was
     * asked for. A group command is unacknowledged, so a driver that ignored it
     * and one that took it are identical from here until something asks.
     */
    uint16_t mask = 0u;
    err = shell_address_read_groups(addr, &mask);
    if (err != DALI_OK) {
        shell_printf("address: %s g%u sent, but a%u did not report its groups "
                     "back (%s)\r\n",
                     verb, (unsigned)group, (unsigned)addr, shell_err(err));
        return;
    }

    const bool member = (mask & (uint16_t)(1u << group)) != 0u;
    if (member != add) {
        shell_printf("address: a%u did not take '%s g%u' -- it reads back as %s "
                     "the group\r\n",
                     (unsigned)addr, verb, (unsigned)group,
                     member ? "still in" : "not in");
    }
    shell_address_print_groups(addr, mask);
}

/* ---------------------------------------------------------------------------
 * The device space
 *
 * `address d<N> set d<M>` and `address d<N> clear`, the Part 103 counterparts
 * of the two re-addressing arms above. Separate functions rather than a flag
 * through the gear ones, for the reason the two commissioning walks are
 * separate modules: the frames differ at every step -- a 24-bit device DTR0
 * instead of the 16-bit gear one, a different SET SHORT ADDRESS DTR0, and a
 * different presence probe -- and one function taking a space flag would be one
 * edit away from loading a gear DTR0 and addressing a control device with it.
 *
 * What is shared is the discipline: probe both ends, write atomically, and read
 * the result back off the bus rather than reporting what was asked for.
 * --------------------------------------------------------------------------*/

/*
 * Is there a control device at this address?
 *
 * QUERY NUMBER OF INSTANCES is the question discovery uses to decide the same
 * thing, so the verb and the scan agree on what "a device is here" means. Every
 * control device answers it, and there is no device-space QUERY STATUS to
 * prefer.
 */
static ShellPresence shell_device_presence(uint8_t addr, DaliError *err_out)
{
    DaliFrame frame;
    DaliFrame reply = {0u, 0u};

    DaliError err = dali_build_device_command(addr,
                                              DALI_CMD_QUERY_NUMBER_OF_INSTANCES,
                                              &frame);
    if (err == DALI_OK) {
        err = shell_sched_sync(
            &frame,
            true,
            shell_command_reply_retries_left(DALI_CMD_QUERY_NUMBER_OF_INSTANCES),
            false,
            &reply);
    }
    if (err == DALI_OK && reply.bit_length != DALI_BACKWARD_FRAME_BITS) {
        err = DALI_ERR_MALFORMED;
    }
    if (err_out != NULL) {
        *err_out = err;
    }

    if (err == DALI_OK) {
        return SHELL_PRESENCE_PRESENT;
    }
    if (err == DALI_ERR_TIMEOUT) {
        return SHELL_PRESENCE_ABSENT;
    }
    return SHELL_PRESENCE_UNKNOWN;
}

/*
 * The device arms write through shell_address_write() as the gear arms do. Its
 * frames come from dali_restore_build_move_sequence(), the builder `restore
 * apply` sends, so the two cannot drift apart on what a device reads from
 * DTR0. They did once: both loaded (a << 1) | 1, which put a device the 2k bus
 * asked to go to d2 on d5.
 */
static void shell_device_address_set(uint8_t from, uint8_t to)
{
    if (from == to) {
        shell_printf("address: d%u already answers d%u; nothing sent\r\n",
                     (unsigned)from, (unsigned)to);
        return;
    }

    DaliError err = DALI_OK;

    /* The destination must be empty first, for the reason the gear arm probes
     * it: two control devices on one short address is a contested state nothing
     * on the bus can separate remotely. */
    ShellPresence dest = shell_device_presence(to, &err);
    if (dest == SHELL_PRESENCE_PRESENT) {
        shell_printf("address: d%u already answers; refusing to move d%u onto "
                     "it\r\n", (unsigned)to, (unsigned)from);
        return;
    }
    if (dest == SHELL_PRESENCE_UNKNOWN) {
        shell_printf("address: cannot tell whether d%u is free (%s); nothing "
                     "sent\r\n", (unsigned)to, shell_err(err));
        return;
    }

    ShellPresence src = shell_device_presence(from, &err);
    if (src == SHELL_PRESENCE_ABSENT) {
        shell_printf("address: d%u does not answer; nothing to re-address\r\n",
                     (unsigned)from);
        return;
    }
    if (src == SHELL_PRESENCE_UNKNOWN) {
        shell_printf("address: cannot tell what is at d%u (%s); nothing sent\r\n",
                     (unsigned)from, shell_err(err));
        return;
    }

    /* DTR0 is the destination itself: the device space does not encode. */
    shell_printf("address: d%u -> d%u (device DTR0=%u)\r\n",
                 (unsigned)from, (unsigned)to, (unsigned)to);

    if (!shell_address_write(DALI_SNAPSHOT_SPACE_DEVICE, from, to, false)) {
        return;
    }

    DaliError     dest_err = DALI_OK;
    ShellPresence now_to   = shell_device_presence(to, &dest_err);
    if (now_to == SHELL_PRESENCE_ABSENT) {
        /* As for gear: did the device stay, or go somewhere nobody chose. */
        DaliError     stay_err = DALI_OK;
        ShellPresence stayed   = shell_device_presence(from, &stay_err);
        if (stayed == SHELL_PRESENCE_PRESENT) {
            shell_printf("address: d%u does not answer after the write, and d%u "
                         "still does -- the device did not move\r\n",
                         (unsigned)to, (unsigned)from);
        } else if (stayed == SHELL_PRESENCE_ABSENT) {
            shell_printf("address: neither d%u nor d%u answers after the write "
                         "-- run 'discover' to find the device\r\n",
                         (unsigned)to, (unsigned)from);
        } else {
            shell_printf("address: d%u does not answer after the write, and "
                         "whether d%u still does is unreadable (%s); run "
                         "'discover'\r\n", (unsigned)to, (unsigned)from,
                         shell_err(stay_err));
        }
        return;
    }
    if (now_to != SHELL_PRESENCE_PRESENT) {
        shell_printf("address: whether d%u answers after the write is unreadable "
                     "(%s); run 'discover' -- the device may still be at d%u\r\n",
                     (unsigned)to, shell_err(dest_err), (unsigned)from);
        return;
    }

    DaliError     src_err  = DALI_OK;
    ShellPresence now_from = shell_device_presence(from, &src_err);
    if (now_from == SHELL_PRESENCE_PRESENT) {
        shell_printf("address: d%u still answers as well; two control devices "
                     "may now share an address -- run 'discover' before sending "
                     "anything else\r\n", (unsigned)from);
        return;
    }
    if (now_from != SHELL_PRESENCE_ABSENT) {
        shell_printf("address: d%u answers d%u, but whether d%u went silent is "
                     "unreadable (%s); run 'discover'\r\n",
                     (unsigned)to, (unsigned)to, (unsigned)from,
                     shell_err(src_err));
        return;
    }

    shell_printf("address: d%u confirmed, d%u silent\r\n",
                 (unsigned)to, (unsigned)from);
}

/*
 * `clear` in the device space, and the one place the two spaces are not
 * symmetric.
 *
 * The gear arm has two-sided evidence: silence at the subject, plus a broadcast
 * QUERY MISSING SHORT ADDRESS that turns "this address went quiet" into "and
 * something on the bus is now unaddressed". Part 103 has no such query in this
 * stack, so silence is the whole of the evidence here -- and silence is also
 * what a control device that lost power looks like.
 *
 * Rather than imply a confirmation it cannot make, this says so and names the
 * verb that can settle it: `commission devices` finds unaddressed devices by
 * searching for them, which is the positive evidence this path lacks.
 */
static void shell_device_address_clear(uint8_t addr)
{
    DaliError     err     = DALI_OK;
    ShellPresence subject = shell_device_presence(addr, &err);

    if (subject == SHELL_PRESENCE_ABSENT) {
        shell_printf("address: d%u does not answer; nothing to clear\r\n",
                     (unsigned)addr);
        return;
    }

    const bool contested = (subject == SHELL_PRESENCE_UNKNOWN);
    if (contested) {
        shell_printf("address: d%u answers undecodably (%s) -- control devices "
                     "sharing one short address is the expected cause\r\n",
                     (unsigned)addr, shell_err(err));
        shell_printf("address: clearing frees every device on d%u at once. No "
                     "backup holds them -- nothing could read an identity "
                     "through the collision -- so they come back only where "
                     "'commission devices' puts them\r\n", (unsigned)addr);
    } else if (shell_backup_can_restore(DALI_SNAPSHOT_SPACE_DEVICE, addr)) {
        shell_printf("address: the stored backup has an anchored entry for d%u, "
                     "so 'restore apply' can put this device back after it is "
                     "re-addressed\r\n", (unsigned)addr);
    } else {
        shell_printf("address: no anchored backup entry for d%u -- once cleared, "
                     "nothing records that this device belongs here\r\n",
                     (unsigned)addr);
    }

    /* DTR0 carries the literal "no short address" value, which is 0xFF in the
     * device space and the gear space alike. */
    shell_printf("address: d%u -> unaddressed (device DTR0=%u)\r\n",
                 (unsigned)addr,
                 (unsigned)DALI_COMMISSIONING_NO_SHORT_ADDRESS);

    if (!shell_address_write(DALI_SNAPSHOT_SPACE_DEVICE, addr,
                             DALI_COMMISSIONING_NO_SHORT_ADDRESS, contested)) {
        return;
    }

    DaliError     now_err = DALI_OK;
    ShellPresence now     = shell_device_presence(addr, &now_err);

    if (now == SHELL_PRESENCE_PRESENT) {
        if (contested) {
            /* Decodable where it was undecodable is partial progress, not a
             * failure: one device took the write and at least one did not. */
            shell_printf("address: d%u still answers, but decodably now -- one "
                         "device took the clear and another did not. Repeat the "
                         "clear, then run 'discover'\r\n", (unsigned)addr);
        } else {
            shell_printf("address: d%u still answers; the clear did not take -- "
                         "run 'discover'\r\n", (unsigned)addr);
        }
        return;
    }
    if (now != SHELL_PRESENCE_ABSENT) {
        shell_printf("address: whether d%u went silent is unreadable (%s); run "
                     "'discover'\r\n", (unsigned)addr, shell_err(now_err));
        return;
    }

    shell_printf("address: d%u is silent. Part 103 has no missing-address "
                 "broadcast here, so that is the whole of the evidence -- a "
                 "device that dropped off the bus reads the same\r\n",
                 (unsigned)addr);
    if (contested) {
        shell_printf("address: run 'commission devices' to give them distinct "
                     "addresses; finding them there is what confirms the "
                     "clear\r\n");
    } else {
        shell_printf("address: run 'commission devices' to give it an address "
                     "again; finding it there is what confirms the clear\r\n");
    }
}

static void cmd_address(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage =
        dali_cli_command_for_id(DALI_CLI_CMD_ADDRESS);
    DaliTarget subject = {0};

    /*
     * A d<N> subject moves the verb into the control-device space. It is tried
     * first because it is the narrower spelling: dali_cli_parse_device_addr()
     * requires the `d`, so nothing an operator writes for gear can land here by
     * accident, and the two spaces are independent -- gear 5 and device 5 are
     * unrelated units and must never be confused for one.
     */
    uint8_t device_subject = 0u;
    const bool is_device = dali_cli_parse_device_addr(t->tok[1],
                                                      &device_subject);

    /*
     * One short address only. Every arm of this verb reads its result back off
     * the bus, and a group or broadcast subject has no single answer to read:
     * the collision that produces is indistinguishable from silence. Multi-unit
     * edits stay on `config g<N> add-group`, where the docs already say a scan
     * is needed afterwards.
     */
    if (!is_device &&
        (!dali_cli_parse_target(t->tok[1], &subject) ||
         subject.type != DALI_ADDR_SHORT)) {
        shell_printf("address: the subject must be one short address (a0-a%u) "
                     "or one control device (d0-d%u); group and broadcast "
                     "cannot be read back\r\n",
                     (unsigned)DALI_MAX_SHORT_ADDRESS,
                     (unsigned)DALI_MAX_SHORT_ADDRESS);
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    if (!dali_cli_has_subcommand(usage, t->tok[2])) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    const bool is_set   = (strcmp(t->tok[2], "set") == 0);
    const bool is_clear = (strcmp(t->tok[2], "clear") == 0);

    /*
     * `clear` is the one arm with nothing to name: the address it takes away is
     * the subject, and there is no destination. Its argument count differs from
     * the rest, so the shape is checked here rather than by the spec's bounds,
     * which have to declare the widest form.
     */
    DaliTarget arg = {0};
    uint8_t    device_arg = 0u;
    if (is_clear) {
        if (t->count != 3u) {
            shell_printf("address: 'clear' takes no argument\r\n");
            dali_cli_print_usage(&s_out, usage);
            return;
        }
    } else if (is_device) {
        /*
         * The group arms are refused in the device space rather than sent.
         * Part 103 device groups exist, but nothing in this stack reads them
         * back, and every other arm of this verb proves its result by reading
         * it. A write-only `address d5 add g3` would report success on the
         * strength of an unacknowledged frame -- which is the one thing this
         * verb was built not to do.
         */
        if (!is_set) {
            shell_printf("address: '%s' is control gear only. Part 103 device "
                         "groups have no read-back path here, so this verb "
                         "cannot confirm the write\r\n", t->tok[2]);
            return;
        }
        if (t->count != 4u || !dali_cli_parse_device_addr(t->tok[3],
                                                          &device_arg)) {
            shell_printf("address: a d<N> subject takes a control-device "
                         "destination (d0-d%u)\r\n",
                         (unsigned)DALI_MAX_SHORT_ADDRESS);
            return;
        }
    } else {
        if (t->count != 4u || !dali_cli_parse_target(t->tok[3], &arg)) {
            dali_cli_print_usage(&s_out, usage);
            return;
        }

        if (is_set && arg.type != DALI_ADDR_SHORT) {
            shell_printf("address: 'set' takes a short address (a0-a%u)\r\n",
                         (unsigned)DALI_MAX_SHORT_ADDRESS);
            return;
        }
        if (!is_set && arg.type != DALI_ADDR_GROUP) {
            shell_printf("address: '%s' takes a group (g0-g%u)\r\n",
                         t->tok[2], (unsigned)DALI_MAX_GROUP);
            return;
        }
    }

    /*
     * `set` and `clear` are both re-addressing, and are gated exactly as
     * `config <t> set-short-address-dtr0` is — the same command carries both,
     * differing only in what DTR0 holds. A friendlier spelling of a restricted
     * operation that skipped the restriction would be a hole rather than a
     * convenience. Group membership is gated on neither verb.
     */
    if ((is_set || is_clear) &&
        !shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION,
                             is_set ? "address set" : "address clear")) {
        return;
    }

    /* Held across the probes, the write, and the read-back, so the
     * integration's own polling cannot interleave and answer for the unit. */
    if (!shell_bus_claim("address")) {
        shell_printf("address: bus busy\r\n");
        return;
    }

    if (is_device) {
        if (is_set) {
            shell_device_address_set(device_subject, device_arg);
        } else {
            shell_device_address_clear(device_subject);
        }
    } else if (is_set) {
        shell_address_set(subject.address, arg.address);
    } else if (is_clear) {
        shell_address_clear(subject.address);
    } else {
        shell_address_group(subject.address,
                            strcmp(t->tok[2], "add") == 0,
                            arg.address);
    }

    shell_bus_release();
}

/* "3,-,-": primary, group 1 and group 2 in slot order, `-` for an unused slot;
 * "none" when all three are unused. */
static void shell_print_group_slots(const uint8_t *groups)
{
    bool any = false;
    for (uint8_t slot = 0u; slot < DALI_INPUT_INSTANCE_GROUP_SLOTS; slot++) {
        any = any || groups[slot] != DALI_INPUT_INSTANCE_GROUP_NONE;
    }
    if (!any) {
        shell_printf("none");
        return;
    }
    for (uint8_t slot = 0u; slot < DALI_INPUT_INSTANCE_GROUP_SLOTS; slot++) {
        if (slot > 0u) {
            shell_printf(",");
        }
        if (groups[slot] == DALI_INPUT_INSTANCE_GROUP_NONE) {
            shell_printf("-");
        } else {
            shell_printf("%u", (unsigned)groups[slot]);
        }
    }
}

static void shell_print_instance_groups(const uint8_t *groups)
{
    shell_printf(", groups=");
    shell_print_group_slots(groups);
}

static void shell_print_scheme_value(uint8_t scheme)
{
    if (scheme <= (uint8_t)DALI_EVENT_SOURCE_INSTANCE_GROUP) {
        shell_printf("%s", dali_event_source_scheme_name((DaliEventSourceScheme)scheme));
    } else {
        shell_printf("%u", (unsigned)scheme);
    }
}

/* One field of a recorded or read instance, `?` when it is not known. */
static void shell_print_instance_field(uint8_t field, const DaliInstanceSettings *s)
{
    switch (field) {
        case DALI_RESTORE_INSTANCE_ENABLED:
            if (s->has_enabled) {
                shell_printf("%s", s->enabled ? "yes" : "no");
                return;
            }
            break;
        case DALI_RESTORE_INSTANCE_SCHEME:
            if (s->has_event_scheme) {
                shell_print_scheme_value(s->event_scheme);
                return;
            }
            break;
        case DALI_RESTORE_INSTANCE_PRIORITY:
            if (s->has_event_priority) {
                shell_printf("%u", (unsigned)s->event_priority);
                return;
            }
            break;
        case DALI_RESTORE_INSTANCE_FILTER:
            if (s->has_event_filter) {
                shell_printf("0x%06lX", (unsigned long)s->event_filter);
                return;
            }
            break;
        case DALI_RESTORE_INSTANCE_GROUPS:
            if (s->has_instance_groups) {
                shell_print_group_slots(s->instance_groups);
                return;
            }
            break;
        default:
            break;
    }
    shell_printf("?");
}

/* "type 3, enabled yes, scheme device-instance, ...": every field, in the
 * order a restore writes them, so a backup and a plan read alike. */
static void shell_print_instance_settings(const DaliInstanceSettings *s)
{
    static const uint8_t fields[] = {
        DALI_RESTORE_INSTANCE_ENABLED,  DALI_RESTORE_INSTANCE_SCHEME,
        DALI_RESTORE_INSTANCE_PRIORITY, DALI_RESTORE_INSTANCE_FILTER,
        DALI_RESTORE_INSTANCE_GROUPS,
    };
    if (s->has_type) {
        shell_printf("type %u", (unsigned)s->type);
    } else {
        shell_printf("type ?");
    }
    for (uint8_t i = 0u; i < sizeof(fields); i++) {
        shell_printf(", %s ", dali_restore_instance_field_name(fields[i]));
        shell_print_instance_field(fields[i], s);
    }
}

static void shell_print_input_instance(const DaliInputInstanceInfo *info)
{
    if (info == NULL) {
        return;
    }

    shell_printf("  %2u: type=%u %s, usable=%s, source=%s",
           (unsigned)info->instance,
           (unsigned)info->type,
           dali_input_role_name(info->role),
           dali_input_usable_name(info->usable),
           dali_input_role_source_name(info->role_source));

    if (info->has_enabled) {
        shell_printf(", enabled=%s", info->enabled ? "yes" : "no");
    }
    if (info->has_resolution) {
        shell_printf(", resolution=%u", (unsigned)info->resolution);
    }
    if (info->has_status) {
        shell_printf(", status=0x%02X", (unsigned)info->status);
    }
    if (info->has_error) {
        shell_printf(", error=%s", dali_is_yes(info->error) ? "yes" : "no");
    }
    if (info->has_event_scheme) {
        shell_printf(", scheme=");
        shell_print_scheme_value(info->event_scheme);
    }
    if (info->has_event_priority) {
        shell_printf(", priority=%u", (unsigned)info->event_priority);
    }
    if (info->has_instance_groups) {
        shell_print_instance_groups(info->instance_groups);
    }
    shell_printf("\r\n");
}

static void cmd_instances(const DaliCliTokens *t)
{
    uint8_t addr;

    if (!dali_cli_parse_short_addr(t->tok[1], &addr)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_INSTANCES));
        return;
    }

    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliDiscoveryInputDevice input;
    DaliError err = dali_discovery_query_input_device(&transport, addr, &input);
    if (err == DALI_ERR_TIMEOUT) {
        shell_printf("instances: timeout querying device %u\r\n", (unsigned)addr);
        return;
    }
    if (err != DALI_OK) {
        shell_printf("instances: ERR %s\r\n", shell_err(err));
        return;
    }
    shell_input_cache_store(&input);

    DaliDiscoveryInventory *inventory = &s_inventory_scratch;
    if (shell_inventory_snapshot(inventory)) {
        if (dali_discovery_inventory_update_input_device(inventory, &input) == DALI_OK) {
            shell_inventory_replace(inventory);
        }
    }

    uint8_t count = dali_discovery_input_visible_instance_count(&input);
    shell_printf("Input device %u:\r\n", (unsigned)addr);
    if (input.device.instance_count > DALI_INPUT_MAX_INSTANCES) {
        shell_printf("  instances: %u (showing first %u)\r\n",
               (unsigned)input.device.instance_count,
               (unsigned)DALI_INPUT_MAX_INSTANCES);
    } else {
        shell_printf("  instances: %u\r\n", (unsigned)input.device.instance_count);
    }

    for (uint8_t instance = 0u; instance < count; instance++) {
        DaliError type_err = input.instance_type_errors[instance];
        const DaliInputInstanceInfo *info = &input.device.instances[instance];
        if (type_err == DALI_ERR_TIMEOUT) {
            shell_printf("  %2u: type timeout\r\n", (unsigned)instance);
            continue;
        }
        if (type_err != DALI_OK) {
            shell_printf("  %2u: type ERR %s\r\n", (unsigned)instance, shell_err(type_err));
            continue;
        }

        shell_print_input_instance(info);
    }
}

static void shell_print_poll_value(const DaliInputPollResult *poll)
{
    if (poll == NULL) {
        return;
    }

    int width = (int)(poll->value.byte_count * 2u);
    if (width <= 0) {
        width = 2;
    }

    shell_printf(" raw=0x%0*" PRIX32 " bytes=%u",
           width,
           poll->value.value,
           (unsigned)poll->value.byte_count);
}

static void shell_sensor_poll_instance(uint8_t addr,
                                      const DaliInputInstanceInfo *info)
{
    if (info == NULL) {
        return;
    }

    uint8_t expected_bytes = info->has_resolution
                           ? dali_input_poll_bytes_for_resolution(info->resolution)
                           : 1u;
    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliInputPollResult poll;
    DaliError err = dali_input_poll_value(&transport,
                                          addr,
                                          info->instance,
                                          expected_bytes,
                                          &poll);
    shell_sensor_value_cache_store(addr, info, expected_bytes, err, &poll);

    shell_printf("  %2u: type=%u %s",
           (unsigned)info->instance,
           (unsigned)info->type,
           dali_input_role_name(info->role));

    if (info->has_enabled) {
        shell_printf(", enabled=%s", info->enabled ? "yes" : "no");
    }
    if (info->has_resolution) {
        shell_printf(", resolution=%u", (unsigned)info->resolution);
    } else {
        shell_printf(", resolution=unknown");
    }

    if (err == DALI_OK) {
        shell_print_poll_value(&poll);
        shell_printf("\r\n");
    } else if (err == DALI_ERR_TIMEOUT) {
        shell_printf(" poll=timeout\r\n");
    } else {
        shell_printf(" poll=ERR %s\r\n", shell_err(err));
    }
}

static void cmd_sensor(const DaliCliTokens *t)
{
    uint8_t addr;
    uint8_t selected_instance = 0u;
    bool has_selected_instance = t->count == 4u;

    if (!dali_cli_has_subcommand(dali_cli_command_for_id(DALI_CLI_CMD_SENSOR),
                                 t->tok[1]) ||
        !dali_cli_parse_short_addr(t->tok[2], &addr) ||
        (has_selected_instance &&
         !dali_cli_parse_instance(t->tok[3], &selected_instance))) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_SENSOR));
        return;
    }

    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliDiscoveryInputDevice input;
    DaliError err = dali_discovery_query_input_device(&transport, addr, &input);
    if (err == DALI_ERR_TIMEOUT) {
        shell_printf("sensor poll: timeout querying device %u\r\n", (unsigned)addr);
        return;
    }
    if (err != DALI_OK) {
        shell_printf("sensor poll: ERR %s\r\n", shell_err(err));
        return;
    }
    shell_input_cache_store(&input);

    DaliDiscoveryInventory *inventory = &s_inventory_scratch;
    if (shell_inventory_snapshot(inventory)) {
        if (dali_discovery_inventory_update_input_device(inventory, &input) == DALI_OK) {
            shell_inventory_replace(inventory);
        }
    }

    uint8_t count = dali_discovery_input_visible_instance_count(&input);
    shell_printf("Sensor poll %u:\r\n", (unsigned)addr);

    if (has_selected_instance) {
        if (selected_instance >= count) {
            shell_printf("  instance %u not visible; discovered count=%u\r\n",
                   (unsigned)selected_instance,
                   (unsigned)input.device.instance_count);
            return;
        }
        shell_sensor_poll_instance(addr, &input.device.instances[selected_instance]);
        return;
    }

    for (uint8_t instance = 0u; instance < count; instance++) {
        DaliError type_err = input.instance_type_errors[instance];
        if (type_err == DALI_ERR_TIMEOUT) {
            shell_printf("  %2u: type timeout\r\n", (unsigned)instance);
            continue;
        }
        if (type_err != DALI_OK) {
            shell_printf("  %2u: type ERR %s\r\n", (unsigned)instance, shell_err(type_err));
            continue;
        }
        shell_sensor_poll_instance(addr, &input.device.instances[instance]);
    }
}

static void cmd_events(void)
{
#ifndef DALI_HOST_BUILD
    DaliInputEventRecord record;
    uint8_t count = 0u;

    while (shell_event_pop(&record)) {
        shell_print_event_record("event: ", &record);
        count++;
    }

    if (count == 0u) {
        shell_printf("events: none queued\r\n");
    }
    shell_printf("events: drained=%u dropped=%" PRIu32 "\r\n",
           (unsigned)count,
           shell_event_queue_dropped_snapshot());
#endif
}

static void cmd_capture(const DaliCliTokens *t)
{
    const char *action = t->tok[1];

    if (!dali_cli_has_subcommand(dali_cli_command_for_id(DALI_CLI_CMD_CAPTURE),
                                 action)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_CAPTURE));
        return;
    }

    if (strcmp(action, "start") == 0) {
        shell_capture_set_enabled(true);
        shell_printf("capture: started\r\n");
    } else if (strcmp(action, "stop") == 0) {
        shell_capture_set_enabled(false);
        shell_printf("capture: stopped\r\n");
    } else if (strcmp(action, "clear") == 0) {
        shell_capture_reset();
        shell_printf("capture: cleared\r\n");
    } else if (strcmp(action, "status") == 0) {
        uint32_t dropped = 0u;
        bool enabled = false;
        uint8_t count = shell_capture_snapshot(NULL, 0u, &dropped, &enabled);
        shell_printf("capture: %s, count=%u, dropped=%" PRIu32 "\r\n",
               enabled ? "on" : "off",
               (unsigned)count,
               dropped);
    } else if (strcmp(action, "export") == 0) {
        shell_printf("{\r\n");
        shell_print_capture_json();
        shell_printf("\r\n}\r\n");
    } else {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_CAPTURE));
    }
}

static void cmd_find(const DaliCliTokens *t)
{
    uint32_t seconds = SHELL_FIND_SWITCH_DEFAULT_SECONDS;

    if (!dali_cli_has_subcommand(dali_cli_command_for_id(DALI_CLI_CMD_FIND),
                                 t->tok[1]) ||
        (t->count == 3u &&
         !dali_cli_parse_u32(t->tok[2], SHELL_FIND_SWITCH_MAX_SECONDS, &seconds)) ||
        seconds == 0u) {
        shell_printf("usage: find switches [1-%u seconds]\r\n",
               (unsigned)SHELL_FIND_SWITCH_MAX_SECONDS);
        return;
    }

    shell_events_reset();
    shell_switch_mappings_reset();

    shell_printf("find switches: listening for %u seconds; double-press DALI-2 switches or trigger legacy coupler actions.\r\n",
           (unsigned)seconds);
    shell_printf("Run 'discover' first so Device/Instance switch types can be resolved safely.\r\n");

    TickType_t start = xTaskGetTickCount();
    TickType_t duration = pdMS_TO_TICKS(seconds * 1000u);
    DaliInputEventRecord record;

    while ((xTaskGetTickCount() - start) < duration) {
        while (shell_event_pop(&record)) {
            shell_print_event_record("event: ", &record);
            if (shell_event_is_switch_candidate(&record.event)) {
                bool recorded = shell_record_switch_mapping(&record);
                if (recorded) {
                    uint8_t order = shell_switch_mappings_snapshot(NULL, 0u);
                    shell_printf("  mapped switch %u\r\n", (unsigned)order);
                }
            }
        }
        /* This verb sends nothing, so the transport's abort check never runs;
         * without this a disconnected session would hold the task for the full
         * listening window. */
        if (shell_aborted()) {
            shell_printf("find switches: aborted\r\n");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(50u));
    }

    while (shell_event_pop(&record)) {
        shell_print_event_record("event: ", &record);
        if (shell_event_is_switch_candidate(&record.event)) {
            bool recorded = shell_record_switch_mapping(&record);
            if (recorded) {
                uint8_t order = shell_switch_mappings_snapshot(NULL, 0u);
                shell_printf("  mapped switch %u\r\n", (unsigned)order);
            }
        }
    }

    uint8_t mapped = shell_switch_mappings_snapshot(NULL, 0u);
    shell_printf("find switches: mapped=%u dropped=%" PRIu32 "\r\n",
           (unsigned)mapped,
           shell_event_queue_dropped_snapshot());
}

typedef struct {
    bool detailed;
} DiagDiscoveryPrintCtx;

static void shell_discovery_found_cb(uint8_t addr,
                                    const DaliDiscoveryDeviceInfo *device,
                                    void *ctx)
{
    DiagDiscoveryPrintCtx *print_ctx = (DiagDiscoveryPrintCtx *)ctx;
    if (device == NULL || (!device->has_status && !device->has_input_device)) {
        return;
    }

    if (print_ctx != NULL && print_ctx->detailed) {
        if (device->has_status) {
            const char *kind = device->has_device_type
                ? dali_discovery_device_type_name(device->device_type)
                : "unknown-type";
            shell_printf("%02u: present, %s, status=0x%02X",
                   (unsigned)addr, kind, (unsigned)device->status);
            if (device->has_version) {
                char version[DALI_CLI_VERSION_TEXT_MAX];
                dali_cli_format_gear_version(version, sizeof(version),
                                             device->version);
                shell_printf(", %s", version);
            }
            if (device->has_actual_level) {
                shell_printf(", level=%u", (unsigned)device->actual_level);
            }
            if (device->has_groups && device->groups != 0u) {
                shell_printf(", groups=[");
                bool first = true;
                for (uint8_t g = 0u; g < 16u; g++) {
                    if (device->groups & (1u << g)) {
                        if (!first) {
                            shell_printf(",");
                        }
                        shell_printf("%u", (unsigned)g);
                        first = false;
                    }
                }
                shell_printf("]");
            }
            if (device->has_input_device) {
                shell_printf(", input-device(%u instances)", (unsigned)device->instance_count);
            }
            /* Listed, because the address does answer; marked, because more
             * than one unit gave that answer. The scan's note names it again. */
            if (device->has_identity_collision) {
                shell_printf(", contested");
            }
            shell_printf("\r\n");
        } else {
            shell_printf("%02u: input-device, %u instance(s)\r\n",
                   (unsigned)addr,
                   (unsigned)(device->has_instance_count ? device->instance_count : 0u));
        }
    } else {
        if (device->has_status) {
            shell_printf("Device %2u: present (status=0x%02X)%s\r\n",
                   (unsigned)addr,
                   (unsigned)device->status,
                   device->has_identity_collision ? ", contested" : "");
        } else {
            shell_printf("Device %2u: input-device (%u instance(s))\r\n",
                   (unsigned)addr,
                   (unsigned)(device->has_instance_count ? device->instance_count : 0u));
        }
    }
}

/*
 * The quiescence bracket's report, shared by the commissioning walks and by
 * every scan.
 *
 * Silence is the normal case and prints nothing: the operator asked to scan,
 * not to hear about a hardening step that worked. The two states worth a line
 * are a START that never went out — the bus was noisier than the walk assumed,
 * which may explain a phantom result — and a release that failed, which leaves
 * the installation's sensors quiet and is the one an operator has to act on.
 */
static void shell_report_quiescence_bracket(const char *verb,
                                            bool requested,
                                            bool started,
                                            bool state_unknown,
                                            DaliError err)
{
    if (!requested) {
        return;
    }
    if (!started) {
        shell_printf("%s: quiescence not started (%s); control-device traffic "
                     "was not suppressed\r\n",
                     verb, shell_err(err));
    }
    if (state_unknown) {
        shell_printf("%s: STOP QUIESCENT MODE failed; control devices may "
                     "still be silent - run 'quiescent off all'\r\n",
                     verb);
    }
}

static void shell_report_scan_quiescence(const char *verb,
                                         const DaliDiscoveryScanResult *result)
{
    shell_report_quiescence_bracket(verb,
                                    result->quiescence_requested,
                                    result->quiescence_started,
                                    result->quiescent_state_unknown,
                                    result->quiescence_error);
}

/*
 * Every operator-driven walk in this shell takes the bracket, and they all take
 * the same one. The rule is worth keeping that simple: the alternative is a
 * reader working out which walks quiesce and which do not, and a pre-scan whose
 * used-address mask is wrong is worse than a discover that missed a lamp.
 *
 * Two things are deliberately outside it. `find switches` never scans at all —
 * listening for events is that verb's entire purpose. And the integration's own
 * periodic scan passes no options, because an unattended walk that silences
 * occupancy for minutes is a trade nobody is present to accept.
 */
static const DaliDiscoveryScanOptions *shell_scan_options(void)
{
    static const DaliDiscoveryScanOptions options = {
        .quiesce_control_devices = true,
    };
    return &options;
}

static uint8_t shell_discover_bus(bool detailed)
{
    uint8_t found = 0u;
    DaliDiscoveryInventory *inventory = &s_inventory_scratch;
    DaliDiscoveryTransport transport = shell_discovery_transport();
    DiagDiscoveryPrintCtx print_ctx = {
        .detailed = detailed,
    };

    /* Held for the whole walk, so the integration's own polling does not
     * interleave queries into it. */
    if (!shell_bus_claim("scan")) {
        shell_printf("scan: bus busy\r\n");
        return 0u;
    }

    /*
     * Snapshot the ignored-RX classes across the walk.
     *
     * These used to be one number and one note, and on a bus with a live
     * sensor the note read as a timing fault when what it actually counted was
     * control-device events landing mid-transmission — loudest while an
     * operator stood in the room doing the commissioning the note interrupted.
     * Each class now gets its own line and only the timing ones are called
     * timing.
     */
    uint32_t early_rx_before = g_dali_stats.rx_reply_early;
    uint32_t late_rx_before  = g_dali_stats.rx_reply_late;
    /* Every event-shaped frame the walk saw, routed or not. Events are routed
     * in every scheduler state now, so the unroutable bucket this note used to
     * read stays at zero; counting only it would report a quiet bus. */
    uint32_t event_rx_before = g_dali_stats.unsolicited_events_routed +
                               g_dali_stats.rx_event_unroutable +
                               g_dali_stats.rx_event_no_subscriber;
    uint32_t other_rx_before = g_dali_stats.rx_reply_superseded +
                               g_dali_stats.rx_undecodable_ignored +
                               g_dali_stats.rx_ignored_unclassified;

    shell_printf("Scanning short addresses 0-%u...\r\n", (unsigned)DALI_MAX_SHORT_ADDRESS);
    DaliDiscoveryScanResult scan_result;
    DaliError err = dali_discovery_scan_ex(inventory,
                                           &transport,
                                           shell_discovery_found_cb,
                                           &print_ctx,
                                           &found,
                                           shell_scan_options(),
                                           &scan_result);
    /*
     * Reported before the error branch, so it covers the aborted and errored
     * exits as well as the clean one. It prints nothing when the bracket worked.
     */
    shell_report_scan_quiescence("scan", &scan_result);
    if (err != DALI_OK) {
        shell_inventory_reset();
        shell_bus_release();
        /* A cancelled walk is the front end going away, not a bus fault. */
        if (err == DALI_ERR_CANCELLED) {
            shell_printf("Scan aborted\r\n");
        } else {
            shell_printf("Scan ERR %s\r\n", shell_err(err));
        }
        return 0u;
    }

    /* Enumerate instances for any detected input devices. */
    for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
        const DaliDiscoveryDeviceInfo *entry =
            dali_discovery_inventory_get(inventory, addr);
        if (entry == NULL || !entry->present || !entry->has_input_device) {
            continue;
        }
        DaliDiscoveryInputDevice input;
        DaliError enum_err =
            dali_discovery_query_input_device(&transport, addr, &input);
        if (enum_err == DALI_OK) {
            (void)dali_discovery_inventory_update_input_device(inventory, &input);
            shell_input_cache_store(&input);
            if (detailed) {
                uint8_t count = dali_discovery_input_visible_instance_count(&input);
                shell_printf("  %02u: %u input instance(s) enumerated\r\n",
                       (unsigned)addr, (unsigned)count);
            }
        } else {
            /*
             * Printed whether or not the walk is detailed. Without it the
             * device line's instance count stood alone, with no enumeration
             * and no error, which reads as a device whose instances were read.
             * The count stays as the device line gave it.
             */
            shell_printf("  d%u: instance enumeration failed (%s); "
                         "`instances %u` retries\r\n",
                         (unsigned)addr, shell_err(enum_err), (unsigned)addr);
        }
    }

    shell_inventory_replace(inventory);
    shell_bus_release();

    /* Tell the integration its cached view of the bus is stale before saying
     * the scan is done, so an operator reading the next line is looking at a
     * surface that has already been told to catch up. */
    if (s_session.hooks.inventory_changed != NULL) {
        s_session.hooks.inventory_changed(s_session.hooks.ctx, inventory);
    }

    uint32_t early_rx = g_dali_stats.rx_reply_early - early_rx_before;
    uint32_t late_rx  = g_dali_stats.rx_reply_late - late_rx_before;
    uint32_t event_rx = (g_dali_stats.unsolicited_events_routed +
                         g_dali_stats.rx_event_unroutable +
                         g_dali_stats.rx_event_no_subscriber) - event_rx_before;
    uint32_t other_rx = (g_dali_stats.rx_reply_superseded +
                         g_dali_stats.rx_undecodable_ignored +
                         g_dali_stats.rx_ignored_unclassified) - other_rx_before;
    shell_printf("Scan complete: %u device(s) found.\r\n", (unsigned)found);
    if (inventory->undecodable_count > 0u) {
        /* Short lines on purpose; see the 128-byte TCP buffer note below. */
        shell_printf("  note: %u address(es) answered undecodably.\r\n",
                     (unsigned)inventory->undecodable_count);
        shell_printf("  Likely gear sharing a short address; reserved, not "
                     "listed, not free.\r\n");
        for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
            const DaliDiscoveryDeviceInfo *entry =
                dali_discovery_inventory_get(inventory, addr);
            if (entry != NULL && entry->has_undecodable_activity) {
                shell_printf("    a%u: contested\r\n", (unsigned)addr);
            }
        }
    }
    if (inventory->identity_collision_count > 0u) {
        /*
         * The same condition the note above reports, and the quieter case of
         * it: units of one product in one state answer every query the walk
         * makes alike, so they are listed above as one unit. Only their
         * identification numbers collide. Without this the second unit is
         * simply missing, with nothing to say where it went, so the remedy is
         * given here rather than left for 'backup save' to name.
         */
        shell_printf("  note: %u listed address(es) hold more than one unit.\r\n",
                     (unsigned)inventory->identity_collision_count);
        shell_printf("  They answer alike; their identification numbers "
                     "collide.\r\n");
        for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
            const DaliDiscoveryDeviceInfo *entry =
                dali_discovery_inventory_get(inventory, addr);
            if (entry != NULL && entry->has_identity_collision) {
                shell_printf("    a%u: contested\r\n", (unsigned)addr);
            }
        }
        shell_printf("  'address aN clear', then 'commission unaddressed', "
                     "separates them.\r\n");
    }
    if (inventory->undecodable_device_count > 0u) {
        /*
         * The control-device address space, which is independent of the gear
         * one: a contested device address does not make the same numeric gear
         * address unavailable, and is not reserved by anything. Named because
         * it used to be dropped as "absent" and reported nowhere at all.
         */
        shell_printf("  note: %u device address(es) answered undecodably.\r\n",
                     (unsigned)inventory->undecodable_device_count);
        shell_printf("  Likely control devices sharing an address; separate "
                     "space from gear.\r\n");
        for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
            const DaliDiscoveryDeviceInfo *entry =
                dali_discovery_inventory_get(inventory, addr);
            if (entry != NULL && entry->has_undecodable_device_activity) {
                shell_printf("    d%u: contested\r\n", (unsigned)addr);
            }
        }
    }
    if (early_rx > 0u || late_rx > 0u) {
        /* Keep this copy deliberately short. The TCP shell owns a 128-byte
         * output buffer (including NUL) and sends one buffer per callback. */
        shell_printf("  note: %" PRIu32 " early / %" PRIu32 " late reply(s) "
                     "outside the window.\r\n", early_rx, late_rx);
        shell_printf("  This one is timing; inspect it if a known device is "
                     "missing.\r\n");
    }
    if (event_rx > 0u) {
        shell_printf("  note: %" PRIu32 " control-device event(s) arrived "
                     "mid-walk.\r\n", event_rx);
        shell_printf("  Expected on a bus with sensors. Not a fault, and not a "
                     "timing signal.\r\n");
    }
    if (other_rx > 0u) {
        shell_printf("  note: %" PRIu32 " other RX observation(s) ignored "
                     "(noise, duplicates).\r\n", other_rx);
    }
    return found;
}

static void cmd_scan(void)
{
#ifndef DALI_HOST_BUILD
    (void)shell_discover_bus(false);
#endif
}

static void cmd_discover(void)
{
#ifndef DALI_HOST_BUILD
    (void)shell_discover_bus(true);
#endif
}

static void cmd_inventory(void)
{
#ifndef DALI_HOST_BUILD
    uint8_t found = 0u;
    DaliDiscoveryInventory *inventory = &s_inventory_scratch;

    if (!shell_inventory_snapshot(inventory)) {
        shell_printf("inventory: empty; run discover first\r\n");
        return;
    }
    for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
        const DaliDiscoveryDeviceInfo *entry =
            dali_discovery_inventory_get(inventory, addr);
        if (entry != NULL && entry->has_undecodable_activity) {
            /* Not counted as a device: the scan proved something is here but
             * could not read what. Listed so the address is not read as free. */
            shell_printf("%02u: contested (undecodable reply)\r\n",
                         (unsigned)addr);
            continue;
        }
        if (entry != NULL && entry->present &&
            (entry->has_status || entry->has_input_device)) {
            if (entry->has_status) {
                const char *kind = entry->has_device_type
                    ? dali_discovery_device_type_name(entry->device_type)
                    : "unknown-type";
                shell_printf("%02u: %s, status=0x%02X", (unsigned)addr, kind, (unsigned)entry->status);
            } else {
                shell_printf("%02u: input-device", (unsigned)addr);
            }
            if (entry->has_version) {
                char version[DALI_CLI_VERSION_TEXT_MAX];
                dali_cli_format_gear_version(version, sizeof(version),
                                             entry->version);
                shell_printf(", %s", version);
            }
            if (entry->has_actual_level) {
                shell_printf(", level=%u", (unsigned)entry->actual_level);
            }
            if (entry->has_groups) {
                shell_printf(", groups=[");
                bool first_group = true;
                for (uint8_t g = 0u; g < 16u; g++) {
                    if (entry->groups & (1u << g)) {
                        if (!first_group) {
                            shell_printf(",");
                        }
                        shell_printf("%u", (unsigned)g);
                        first_group = false;
                    }
                }
                shell_printf("]");
            }
            if (entry->has_input_device) {
                shell_printf(", input-device(%u instances)", (unsigned)entry->instance_count);
            }
            if (entry->has_identity_collision) {
                shell_printf(", contested (identity collides)");
            }
            shell_printf("\r\n");
            found++;
        }
    }

    shell_printf("Inventory: %u device(s)", (unsigned)found);
    /* Both kinds of contested gear address. The second kind is also counted
     * as a device above, because it is listed; the two counts overlap there. */
    const unsigned gear_contested = (unsigned)inventory->undecodable_count +
                                    (unsigned)inventory->identity_collision_count;
    if (gear_contested > 0u) {
        shell_printf(", %u contested", gear_contested);
    }
    if (inventory->undecodable_device_count > 0u) {
        shell_printf(", %u contested (device space)",
                     (unsigned)inventory->undecodable_device_count);
    }
    shell_printf("\r\n");
#endif
}

static void shell_commission_progress_cb(const DaliCommissioningEvent *event,
                                        void *ctx)
{
#ifndef DALI_HOST_BUILD
    (void)ctx;
    if (event == NULL) {
        return;
    }

    switch (event->kind) {
        case DALI_COMMISSIONING_EVENT_INITIALISED:
            shell_printf("commission: initialise unaddressed\r\n");
            break;

        case DALI_COMMISSIONING_EVENT_RANDOMISED:
            shell_printf("commission: randomise\r\n");
            break;

        case DALI_COMMISSIONING_EVENT_SEARCH_FOUND:
            shell_printf("commission: found random=0x%06" PRIX32
                   " -> short %u\r\n",
                   event->random_address,
                   (unsigned)event->short_address);
            break;

        case DALI_COMMISSIONING_EVENT_ASSIGNED:
            shell_printf("commission: assigned short %u"
                   " (count=%u)\r\n",
                   (unsigned)event->short_address,
                   (unsigned)event->assigned_count);
            break;

        case DALI_COMMISSIONING_EVENT_NO_MORE_DEVICES:
            shell_printf("commission: no more unaddressed devices\r\n");
            break;

        case DALI_COMMISSIONING_EVENT_ADDRESS_SPACE_FULL:
            shell_printf("commission: no free short addresses\r\n");
            break;

        case DALI_COMMISSIONING_EVENT_DUPLICATE_RANDOM_ADDRESS:
            shell_printf("commission: random=0x%06" PRIX32
                   " answered from two gear; short %u taken back,"
                   " both left unaddressed\r\n",
                   event->random_address,
                   (unsigned)event->short_address);
            break;

        case DALI_COMMISSIONING_EVENT_TERMINATED:
            shell_printf("commission: terminate\r\n");
            break;

        default:
            break;
    }
#else
    (void)event;
    (void)ctx;
#endif
}

/*
 * What the quiescence bracket did, on every exit path.
 *
 * Silence is the normal case and prints nothing: the operator asked to
 * commission, not to hear about a hardening step that worked. The two states
 * worth a line are a START that never went out — the run was noisier than it
 * looked, which may explain a phantom device — and a release that failed, which
 * leaves the installation's sensors quiet and is the one an operator has to act
 * on.
 */
static void shell_report_quiescence(const DaliCommissioningResult *result)
{
    shell_report_quiescence_bracket("commission",
                                    result->quiescence_requested,
                                    result->quiescence_started,
                                    result->quiescent_state_unknown,
                                    result->quiescence_error);
}

/*
 * The cross-part guard, reported only when it failed.
 *
 * Silence on success is right: nothing acknowledges a Part 103 TERMINATE, so a
 * line saying it worked would claim more than the bus said. A failure earns a
 * line because it names what is no longer being prevented.
 */
static void shell_report_cross_part(const DaliCommissioningResult *result)
{
    if (!result->cross_part_terminate_attempted ||
        result->cross_part_error == DALI_OK) {
        return;
    }
    shell_printf("commission: Part 103 TERMINATE failed (%s); a control device "
                 "in its own\r\n"
                 "  addressing state could have answered COMPARE as gear - "
                 "check the post-scan.\r\n",
                 shell_err(result->cross_part_error));
}

/*
 * How one address space names an address in operator-facing text. The walks
 * already print `a5` and `d5`, and the whole point of the post-scan is telling
 * an operator which unit to go and look at, so the prefix has to follow the
 * space the audit was taken in.
 */
static char shell_commission_address_prefix(DaliCommissioningAddressSpace space)
{
    return (space == DALI_COMMISSIONING_SPACE_DEVICE) ? 'd' : 'a';
}

/* "gear"/"device", for the sentences that have to name what collided. */
static const char *shell_commission_unit_noun(DaliCommissioningAddressSpace space)
{
    return (space == DALI_COMMISSIONING_SPACE_DEVICE) ? "control devices"
                                                      : "gear";
}

/* One "    a5: reason" line per address in a mask. */
static void shell_print_address_mask(DaliCommissioningAddressSpace space,
                                     uint64_t mask,
                                     const char *reason)
{
    const char prefix = shell_commission_address_prefix(space);
    for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
        if ((mask & ((uint64_t)1u << addr)) != 0u) {
            shell_printf("    %c%u: %s\r\n", prefix, (unsigned)addr, reason);
        }
    }
}

/*
 * Say what the post-scan found, given the audit that compared it to the
 * pre-scan.
 *
 * Until this existed the post-scan printed a device count and nothing else,
 * which is exactly the shape that hides an equal-random-address collision. Two
 * units that RANDOMISE to the same 24-bit value are selected together,
 * programmed together, and withdrawn together: the walk reports one assignment,
 * the bus ends up with two units on one short address, and every step returns
 * DALI_OK. The scan already sees it — a query to that address draws two
 * overlapping replies and lands as undecodable activity — it simply was not
 * being read.
 *
 * This detects; it does not recover. Recovery needs the walk itself to notice
 * co-selection at VERIFY and re-open a per-address INITIALISE window on the
 * pair.
 */
static void shell_report_commission_audit(const char *verb,
                                          DaliCommissioningAddressSpace space,
                                          const DaliCommissioningAudit *audit,
                                          bool run_failed)
{
    const char *noun = shell_commission_unit_noun(space);

    shell_print_address_mask(space, audit->contested,
                             "contested - two units answered as one");
    shell_print_address_mask(space, audit->silent,
                             "assigned but silent in the post-scan");

    shell_printf("%s: post-scan confirmed %u of %u assignment(s)\r\n",
                 verb,
                 (unsigned)audit->confirmed_count,
                 (unsigned)audit->assigned_count);

    if (audit->contested_count > 0u) {
        shell_printf("  note: %u assigned address(es) answered undecodably.\r\n"
                     "  Two %s generated the same random address and were "
                     "programmed together;\r\n"
                     "  both hold that short address now and neither can be "
                     "reached alone.\r\n"
                     "  Separate them physically, then re-run the walk.\r\n",
                     (unsigned)audit->contested_count,
                     noun);
    }
    if (audit->silent_count > 0u) {
        shell_printf("  note: %u assigned address(es) did not answer.\r\n"
                     "  VERIFY confirmed the write, so the unit took it and "
                     "then went quiet -\r\n"
                     "  a reply landing outside the window, or a unit that left "
                     "the bus.\r\n",
                     (unsigned)audit->silent_count);
    }

    /*
     * Addresses the run occupied without recording. A completed walk cannot
     * produce these; an aborted one can, because PROGRAM SHORT ADDRESS goes out
     * before the assignment is recorded and two of the abort paths sit in
     * between. This is the finding the failure path existed to hide.
     */
    if (audit->unrecorded_count > 0u) {
        shell_printf("  note: address(es) occupied now that were free before "
                     "and that this run\r\n"
                     "  did not record as assignments:\r\n");
        shell_print_address_mask(space, audit->unrecorded,
                                 "occupied, unrecorded");
        shell_printf("  A write landed and the run ended before it was "
                     "counted. The address is\r\n"
                     "  taken; treat it as commissioned and re-scan before "
                     "assigning from this range.\r\n");
    }

    /*
     * Contested addresses this run did not assign. A run only ever programs an
     * address the pre-scan proved free, so it cannot have caused these: the bus
     * changed underneath the walk. Another master, a unit that was mid-boot
     * during the pre-scan, or one answering undecodably this time and not last
     * time. Worth naming apart from the collision case, and worth naming even
     * when the address held a healthy unit before — one that stops being
     * readable is the same finding whichever direction it came from.
     */
    if (audit->newly_contested_count > 0u) {
        shell_printf("  note: address(es) newly contested that this run did not "
                     "assign:\r\n");
        shell_print_address_mask(space, audit->newly_contested, "contested");
    }

    if (run_failed && dali_commissioning_audit_is_clean(audit)) {
        shell_printf("  note: the run failed, but every address it had reached "
                     "reads back clean.\r\n");
    }
}

/*
 * Take the post-scan and report it. Shared by both walks and by both of their
 * exits.
 *
 * Running this after a failure is the point. The walk's abort paths are the
 * only ones that can leave a short address written but unrecorded, or a
 * co-selected pair still sharing one — `duplicate_recovery_failed` says in so
 * many words that a pair may not have been taken back — and until this was
 * shared, the failure path returned before any of it was looked at. The
 * successful run, the one least likely to have damaged anything, was the only
 * one that got checked.
 *
 * The scan itself is read-only, so it is safe even when the cleanup TERMINATE
 * could not be transmitted and the bus may still be in initialisation state.
 * That case gets a line of its own: the caller has already said the state is
 * unknown, and this says the scan was taken anyway.
 */
static void shell_commission_post_scan(const char *verb,
                                       DaliCommissioningAddressSpace space,
                                       const DaliDiscoveryTransport *transport,
                                       DaliDiscoveryInventory *inventory,
                                       const DaliCommissioningOccupancy *pre,
                                       const DaliCommissioningAssignment *assignments,
                                       uint8_t assignment_count,
                                       bool run_failed)
{
    shell_printf("%s: verifying with post-scan\r\n", verb);

    uint8_t found = 0u;
    DaliDiscoveryScanResult scan_result;
    DaliError err = dali_discovery_scan_ex(inventory, transport, NULL, NULL,
                                           &found, shell_scan_options(),
                                           &scan_result);
    /*
     * The commissioning walk released its own quiescence before returning, so
     * this verification walk needs its own bracket rather than inheriting one.
     */
    shell_report_scan_quiescence(verb, &scan_result);
    if (err != DALI_OK) {
        shell_inventory_reset();
        shell_printf("%s: post-scan ERR %s\r\n", verb, shell_err(err));
        return;
    }
    shell_inventory_replace(inventory);

    /* The authoritative view: taken after the walk, so it is the one that knows
     * the addresses it just created. It supersedes the pre-scan the caller
     * published before the walk ran. */
    if (s_session.hooks.inventory_changed != NULL) {
        s_session.hooks.inventory_changed(s_session.hooks.ctx, inventory);
    }
    shell_printf("%s: post-scan found=%u\r\n", verb, (unsigned)found);

    DaliCommissioningOccupancy post;
    DaliCommissioningAudit audit;
    if (dali_commissioning_occupancy_from_inventory(inventory, space, &post) !=
            DALI_OK ||
        dali_commissioning_audit(pre, &post, assignments, assignment_count,
                                 &audit) != DALI_OK) {
        shell_printf("%s: post-scan could not be compared to the pre-scan\r\n",
                     verb);
        return;
    }

    shell_report_commission_audit(verb, space, &audit, run_failed);
}

/*
 * Duplicate random addresses, reported whether the run succeeded or failed.
 *
 * Worth printing on the failure path too: the pairs it names were de-addressed
 * before whatever went wrong afterwards, so the operator needs to know they are
 * now unaddressed gear waiting for another run rather than gear that vanished.
 */
static void shell_report_duplicates(const DaliCommissioningResult *result)
{
    if (result->duplicate_count == 0u) {
        return;
    }

    shell_printf("commission: %u random address(es) held by two gear\r\n",
                 (unsigned)result->duplicate_count);

    uint8_t listed = result->duplicate_count;
    if (listed > DALI_COMMISSIONING_MAX_DUPLICATES) {
        listed = DALI_COMMISSIONING_MAX_DUPLICATES;
    }
    for (uint8_t i = 0u; i < listed; i++) {
        shell_printf("    random 0x%06" PRIX32 "\r\n",
                     result->duplicate_random_addresses[i]);
    }
    if (result->duplicate_count > listed) {
        shell_printf("    +%u more\r\n",
                     (unsigned)(result->duplicate_count - listed));
    }

    if (result->duplicate_recovery_failed) {
        shell_printf("  note: a pair could not be taken back off its short "
                     "address.\r\n"
                     "  Two gear may still share it - check the post-scan or "
                     "run 'discover'.\r\n");
        return;
    }

    shell_printf("  note: each pair was de-addressed and left out of this "
                 "run.\r\n"
                 "  They are unaddressed gear now, not missing gear. Run "
                 "'commission unaddressed'\r\n"
                 "  again - they re-randomise, and colliding twice is a 1-in-16M "
                 "event.\r\n");
}

/*
 * `commission devices` — the Part 103 walk.
 *
 * A separate handler rather than a flag through the gear one: the two share a
 * shape but nothing else, and the addresses, encodings and guards they use are
 * exactly what must not get crossed.
 */
static void cmd_commission_devices(uint8_t first_address, uint8_t max_devices)
{
    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliDiscoveryInventory *inventory = &s_inventory_scratch;
    uint8_t found = 0u;

    /* Claimed across the pre-scan and the walk together: the used-address mask
     * is only valid while nothing else has touched the bus since the scan. */
    if (!shell_bus_claim("commission devices")) {
        shell_printf("commission devices: bus busy\r\n");
        return;
    }

    shell_printf("commission devices: pre-scan occupied device addresses\r\n");
    DaliDiscoveryScanResult scan_result;
    DaliError err = dali_discovery_scan_ex(inventory, &transport, NULL, NULL,
                                           &found, shell_scan_options(),
                                           &scan_result);
    shell_report_scan_quiescence("commission devices", &scan_result);
    if (err != DALI_OK) {
        shell_inventory_reset();
        shell_bus_release();
        shell_printf("commission devices: pre-scan ERR %s\r\n", shell_err(err));
        return;
    }
    shell_inventory_replace(inventory);

    const uint64_t used_mask =
        dali_device_commissioning_used_mask_from_inventory(inventory);
    uint8_t occupied = 0u;
    for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
        if ((used_mask & ((uint64_t)1u << addr)) != 0u) {
            occupied++;
        }
    }
    shell_printf("commission devices: occupied=%u\r\n", (unsigned)occupied);

    /* Device space, taken before the walk, for the reason the gear run takes
     * its own: the post-scan reuses this inventory buffer, and without a
     * before-picture it cannot separate what the walk did from what it found. */
    DaliCommissioningOccupancy pre_occupancy;
    (void)dali_commissioning_occupancy_from_inventory(
        inventory, DALI_COMMISSIONING_SPACE_DEVICE, &pre_occupancy);

    DaliDeviceCommissioningOptions options = {
        .first_short_address = first_address,
        .max_devices         = max_devices,
        .used_address_mask   = used_mask,
        .query_short_address = true,
        /* The mirror of the gear run's Part 103 bracket: control gear left in
         * an initialise window can answer the specials this walk emits. */
        .terminate_control_gear = true,
        /*
         * The same bracket the gear walk and every operator-driven scan take.
         * The devices this silences are the ones being searched for, which is
         * why the walk went without it at first; quiescent mode does not gate
         * replies, so what it removes here is this walk's own search targets
         * firing events into its own COMPARE reply windows.
         */
        .quiesce_control_devices = true,
    };

    DaliDeviceCommissioningResult result;
    err = dali_device_commissioning_commission_unaddressed(
        &transport, &options, &result, shell_commission_progress_cb, NULL);

    shell_bus_release();

    shell_report_quiescence_bracket("commission devices",
                                    result.quiescence_requested,
                                    result.quiescence_started,
                                    result.quiescent_state_unknown,
                                    result.quiescence_error);

    if (s_session.hooks.inventory_changed != NULL) {
        s_session.hooks.inventory_changed(s_session.hooks.ctx, inventory);
    }

    if (result.cross_part_error != DALI_OK) {
        shell_printf("commission devices: Part 102 TERMINATE failed (%s); control "
                     "gear left in an addressing window may have answered as a "
                     "device\r\n",
               shell_err(result.cross_part_error));
    }

    if (result.duplicate_count > 0u) {
        shell_printf("commission devices: %u random address(es) held by two "
                     "devices; left unaddressed for a later run\r\n",
               (unsigned)result.duplicate_count);
    }

    if (err != DALI_OK) {
        shell_printf("commission devices: ERR %s after %u assignment(s)\r\n",
               shell_err(err), (unsigned)result.assigned_count);
        if (result.initialisation_state_unknown) {
            shell_printf("commission devices: TERMINATE not confirmed; control "
                         "devices may still be in addressing state\r\n");
        }
        /* Same reasoning as the gear walk's failure path: termination_required
         * marks the point past which a PROGRAM SHORT ADDRESS can have gone out,
         * and the abort paths that sit between that write and the assignment
         * record are exactly the ones nothing else looks at. */
        if (result.termination_required) {
            if (result.initialisation_state_unknown) {
                shell_printf("commission devices: post-scan runs read-only; the "
                             "bus may still be in addressing state\r\n");
            }
            shell_commission_post_scan("commission devices",
                                       DALI_COMMISSIONING_SPACE_DEVICE,
                                       &transport,
                                       inventory,
                                       &pre_occupancy,
                                       result.assignments,
                                       result.assigned_count,
                                       true);
        }
        return;
    }

    shell_printf("commission devices: complete assigned=%u",
           (unsigned)result.assigned_count);
    if (result.no_more_devices) {
        shell_printf(", no more unaddressed devices");
    }
    if (result.address_space_full) {
        shell_printf(", address space full");
    }
    shell_printf("\r\n");

    for (uint8_t i = 0u; i < result.assigned_count; i++) {
        shell_printf("  d%u <- random=0x%06" PRIX32 "\r\n",
               (unsigned)result.assignments[i].short_address,
               result.assignments[i].random_address);
    }

    if (result.assigned_count > 0u || result.duplicate_count > 0u) {
        shell_commission_post_scan("commission devices",
                                   DALI_COMMISSIONING_SPACE_DEVICE,
                                   &transport,
                                   inventory,
                                   &pre_occupancy,
                                   result.assignments,
                                   result.assigned_count,
                                   false);
    }
}

static void cmd_commission(const DaliCliTokens *t)
{
    uint8_t first_address = 0u;
    uint8_t max_devices = 0u;

    if (!dali_cli_has_subcommand(dali_cli_command_for_id(DALI_CLI_CMD_COMMISSION),
                                 t->tok[1]) ||
        (t->count >= 3u &&
         !dali_cli_parse_u8(t->tok[2], DALI_MAX_SHORT_ADDRESS, &first_address)) ||
        (t->count == 4u &&
         !dali_cli_parse_u8(t->tok[3], DALI_SHORT_ADDRESS_COUNT, &max_devices))) {
        shell_printf("usage: commission unaddressed|devices [0-%u] [0-%u]\r\n",
               (unsigned)DALI_MAX_SHORT_ADDRESS,
               (unsigned)DALI_SHORT_ADDRESS_COUNT);
        return;
    }

    if (strcmp(t->tok[1], "devices") == 0) {
        cmd_commission_devices(first_address, max_devices);
        return;
    }

    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliDiscoveryInventory *inventory = &s_inventory_scratch;
    uint8_t found = 0u;

    /*
     * Claimed across the pre-scan and the addressing walk together, not once
     * per phase: the used-address mask the walk assigns from is only valid as
     * long as nothing else has touched the bus since the scan that produced it.
     */
    if (!shell_bus_claim("commission")) {
        shell_printf("commission: bus busy\r\n");
        return;
    }

    shell_printf("commission: pre-scan occupied short addresses\r\n");
    DaliDiscoveryScanResult scan_result;
    DaliError err = dali_discovery_scan_ex(inventory,
                                           &transport,
                                           NULL,
                                           NULL,
                                           &found,
                                           shell_scan_options(),
                                           &scan_result);
    shell_report_scan_quiescence("commission", &scan_result);
    if (err != DALI_OK) {
        shell_inventory_reset();
        shell_bus_release();
        shell_printf("commission: pre-scan ERR %s\r\n", shell_err(err));
        return;
    }
    shell_inventory_replace(inventory);
    shell_printf("commission: occupied=%u\r\n", (unsigned)found);

    /*
     * Taken before the walk touches the bus, and kept as masks because the
     * post-scan reuses this same inventory buffer. Without it the post-scan
     * cannot tell a contested address this run created from one it inherited
     * and correctly refused to assign, nor an address the walk wrote to from
     * one that was already occupied.
     */
    DaliCommissioningOccupancy pre_occupancy;
    (void)dali_commissioning_occupancy_from_inventory(
        inventory, DALI_COMMISSIONING_SPACE_GEAR, &pre_occupancy);

    DaliCommissioningOptions options = {
        .first_short_address = first_address,
        .max_devices = max_devices,
        .used_address_mask =
            dali_commissioning_used_mask_from_inventory(inventory),
        .query_short_address = true,
        /* Silence control devices for the run. An event frame landing in a
         * COMPARE reply window reads as YES and invents gear that is not
         * there; this is the cheap half of not letting that happen. */
        .quiesce_control_devices = true,
        /* The other half of the same problem: quiescence stops a control device
         * transmitting, this stops one sitting in its own addressing state and
         * answering COMPARE as gear that is not there. */
        .terminate_control_devices = true,
    };
    DaliCommissioningResult result;
    err = dali_commissioning_commission_unaddressed(
        &transport,
        &options,
        &result,
        shell_commission_progress_cb,
        NULL);

    shell_bus_release();

    /*
     * Commissioning changes which short addresses exist, so the integration's
     * cached view is stale on both the success and the partial-failure path.
     *
     * What it gets here is the pre-scan: the only inventory that exists at this
     * point, and still accurate about the gear that was already addressed —
     * which is what group membership is made of. Freshly assigned gear belongs
     * to no group, so its absence is not a wrong answer. The post-scan below
     * supersedes it whenever the run got far enough to produce one, and every
     * early return above leaves this as the last word.
     */
    if (s_session.hooks.inventory_changed != NULL) {
        s_session.hooks.inventory_changed(s_session.hooks.ctx, inventory);
    }

    if (err != DALI_OK) {
        ESP_LOGW(TAG,
                 "commission failed err=%d assignments=%u cleanup_attempted=%u "
                 "terminate_tx=%u cleanup_err=%d init_state_unknown=%u",
                 (int)err,
                 (unsigned)result.assigned_count,
                 result.termination_attempted ? 1u : 0u,
                 result.terminate_tx_succeeded ? 1u : 0u,
                 (int)result.cleanup_error,
                 result.initialisation_state_unknown ? 1u : 0u);
        if (result.termination_attempted &&
            !result.terminate_tx_succeeded) {
            shell_printf("commission: cleanup terminate ERR %s; "
                         "initialisation state unknown\r\n",
                         shell_err(result.cleanup_error));
        }
        shell_report_quiescence(&result);
        shell_report_duplicates(&result);
        shell_report_cross_part(&result);
        shell_printf("commission: ERR %s after %u assignment(s)\r\n",
               shell_err(err),
               (unsigned)result.assigned_count);
        /*
         * Verify anyway, and gate on termination_required rather than on
         * assigned_count: that flag says the walk reached INITIALISE, which is
         * the point past which a PROGRAM SHORT ADDRESS can have gone out. Two
         * of the abort paths sit between that write and the assignment record,
         * so a run that claims nothing can still have addressed something, and
         * duplicate_recovery_failed says outright that a pair may still be
         * sharing an address. This is the only look anything takes at it.
         */
        if (result.termination_required) {
            if (result.initialisation_state_unknown) {
                shell_printf("commission: post-scan runs read-only; the bus may "
                             "still be in initialisation state\r\n");
            }
            shell_commission_post_scan("commission",
                                       DALI_COMMISSIONING_SPACE_GEAR,
                                       &transport,
                                       inventory,
                                       &pre_occupancy,
                                       result.assignments,
                                       result.assigned_count,
                                       true);
        }
        return;
    }

    ESP_LOGI(TAG,
             "commission complete assignments=%u terminate_tx=%u",
             (unsigned)result.assigned_count,
             result.terminate_tx_succeeded ? 1u : 0u);
    shell_report_quiescence(&result);
    shell_report_duplicates(&result);
    shell_report_cross_part(&result);
    shell_printf("commission: complete assigned=%u",
           (unsigned)result.assigned_count);
    if (result.no_more_devices) {
        shell_printf(" no-more-devices=yes");
    }
    if (result.address_space_full) {
        shell_printf(" address-space-full=yes");
    }
    shell_printf("\r\n");

    for (uint8_t i = 0u; i < result.assigned_count; i++) {
        const DaliCommissioningAssignment *assignment =
            &result.assignments[i];
        shell_printf("  short %u <= random 0x%06" PRIX32,
               (unsigned)assignment->short_address,
               assignment->random_address);
        if (assignment->has_query_short) {
            shell_printf(" query=0x%02X",
                   (unsigned)assignment->query_short_raw);
        }
        shell_printf("\r\n");
    }

    /*
     * Duplicates count as a reason to verify even with nothing assigned: the
     * pair was de-addressed and withdrawn, and the post-scan is what shows the
     * de-address took. A completed run that assigned nothing and hit no
     * duplicate wrote nothing, and re-scanning it would only repeat the
     * pre-scan taken moments earlier.
     */
    if (result.assigned_count > 0u || result.duplicate_count > 0u) {
        shell_commission_post_scan("commission",
                                   DALI_COMMISSIONING_SPACE_GEAR,
                                   &transport,
                                   inventory,
                                   &pre_occupancy,
                                   result.assignments,
                                   result.assigned_count,
                                   false);
    }
}

/*
 * `export config` — the integration's YAML, not the bus's state.
 *
 * Delegated to the front end (see DaliShellHooks.export_config): the answer is
 * "what is this device configured as", which the shell does not know and the
 * serial console's firmware does not have.
 */
static void cmd_export_config(void)
{
    DaliDiscoveryInventory *inventory = &s_inventory_scratch;

    if (s_session.hooks.export_config == NULL) {
        shell_printf("export config: this firmware is not configured by YAML; "
                     "nothing to export\r\n");
        return;
    }

    /*
     * The input cache goes across as a lookup rather than a copy: it is up to
     * SHELL_INPUT_CACHE_MAX full instance records, the hook reads a handful of
     * addresses out of it, and shell_input_cache_lookup() already takes the
     * critical section that makes a read safe against the DALI task.
     */
    s_session.hooks.export_config(s_session.hooks.ctx,
                                  &s_out,
                                  shell_inventory_snapshot(inventory) ? inventory
                                                                      : NULL,
                                  shell_input_cache_lookup);
}

/* Bare uppercase hex, no separators, inside a JSON string. This is the
 * inventory export's own formatting and not the snapshot blob: `backup export`
 * is what produces something `backup import` reads back. */
static void shell_print_json_hex(const uint8_t *data, uint8_t count)
{
    for (uint8_t i = 0u; i < count; i++) {
        shell_printf("%02X", (unsigned)data[i]);
    }
}

static void cmd_export_inventory(void)
{
    DaliDiscoveryInventory *inventory = &s_inventory_scratch;
    bool has_inventory;
    static DiagSwitchMapping mappings[SHELL_SWITCH_MAPPING_MAX];
    uint8_t mapping_count;

    has_inventory = shell_inventory_snapshot(inventory);
    mapping_count = shell_switch_mappings_snapshot(mappings, SHELL_SWITCH_MAPPING_MAX);

    shell_printf("{\r\n");
    /* 2 adds the Bank 0 identity block, level window, dimming curve and scene
     * levels — the fields a restore needs. A version-1 consumer sees only new
     * optional keys, but a restore reading a version-1 export has no anchor.
     * 3 adds the addresses more than one unit answers at: `contested_gear`,
     * `undecodable_device`, and `identity_collision` on a listed device. A
     * version-2 export left out every address whose reply did not decode, so
     * it read a shared address as a free one. */
    shell_printf("  \"schema_version\": 3,\r\n");
    shell_printf("  \"devices\": [\r\n");
    bool first_device = true;
    if (has_inventory) {
        for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
            const DaliDiscoveryDeviceInfo *entry =
                dali_discovery_inventory_get(inventory, addr);
            if (entry == NULL || !entry->present) {
                continue;
            }

            if (!first_device) {
                shell_printf(",\r\n");
            }
            first_device = false;

            DaliDiscoveryInputDevice cached_input;
            bool has_input_cache = shell_input_cache_lookup(addr, &cached_input);

            shell_printf("    { \"address\": %u, \"present\": true",
                   (unsigned)addr);
            /* It answered as one unit, but its identity read collided: more
             * than one unit is on this address. Also in contested_gear. */
            if (entry->has_identity_collision) {
                shell_printf(", \"identity_collision\": true");
            }
            if (entry->has_status) {
                shell_printf(", \"status\": %u, \"status_hex\": \"0x%02X\"",
                       (unsigned)entry->status,
                       (unsigned)entry->status);
            }
            if (entry->has_device_type) {
                shell_printf(", \"device_type\": %u, \"device_type_name\": \"%s\"",
                       (unsigned)entry->device_type,
                       dali_discovery_device_type_name(entry->device_type));
            }
            if (entry->has_version) {
                shell_printf(", \"version\": %u", (unsigned)entry->version);
            }
            if (entry->has_actual_level) {
                shell_printf(", \"actual_level\": %u", (unsigned)entry->actual_level);
            }
            if (entry->has_groups) {
                shell_printf(", \"groups\": [");
                bool first_group = true;
                for (uint8_t g = 0u; g < 16u; g++) {
                    if (entry->groups & (1u << g)) {
                        if (!first_group) {
                            shell_printf(", ");
                        }
                        shell_printf("%u", (unsigned)g);
                        first_group = false;
                    }
                }
                shell_printf("]");
            }
            /*
             * The Bank 0 identity. This is what makes the export a backup
             * rather than a listing: the identification number is the only
             * property of a unit that a re-address cannot change, so it is the
             * anchor `restore` matches on. GTIN is reporting only — every
             * driver of one product line reports the same one.
             */
            if (entry->has_identity) {
                shell_printf(", \"gtin\": \"");
                shell_print_json_hex(entry->identity.gtin,
                                     DALI_MEMORY_BANK0_GTIN_LEN);
                shell_printf("\", \"identification\": \"");
                shell_print_json_hex(entry->identity.serial,
                                     DALI_MEMORY_BANK0_IDENTIFICATION_LEN);
                shell_printf("\"");
                shell_printf(", \"firmware\": \"%u.%u\"",
                       (unsigned)entry->identity.fw_major,
                       (unsigned)entry->identity.fw_minor);
                shell_printf(", \"hardware\": \"%u.%u\"",
                       (unsigned)entry->identity.hw_major,
                       (unsigned)entry->identity.hw_minor);
            }

            /*
             * The control device's own Bank 0, from the device address space.
             * Emitted under its own keys because it describes a different unit
             * than `identification` does whenever both are present.
             */
            if (entry->has_device_identity) {
                shell_printf(", \"device_gtin\": \"");
                shell_print_json_hex(entry->device_identity.gtin,
                                     DALI_MEMORY_BANK0_GTIN_LEN);
                shell_printf("\", \"device_identification\": \"");
                shell_print_json_hex(entry->device_identity.serial,
                                     DALI_MEMORY_BANK0_IDENTIFICATION_LEN);
                shell_printf("\"");
            }

            if (entry->has_level_limits) {
                shell_printf(", \"min_level\": %u, \"max_level\": %u",
                       (unsigned)entry->min_level,
                       (unsigned)entry->max_level);
            }
            if (entry->has_dimming_curve) {
                shell_printf(", \"dimming_curve\": \"%s\"",
                       entry->dimming_curve == DALI_DIM_CURVE_LINEAR ? "linear"
                                                                     : "standard");
            }
            if (entry->has_scene_levels) {
                shell_printf(", \"scene_levels\": [");
                for (uint8_t scene = 0u; scene < DALI_SCENE_COUNT; scene++) {
                    if (scene > 0u) {
                        shell_printf(", ");
                    }
                    shell_printf("%u", (unsigned)entry->scene_levels[scene]);
                }
                shell_printf("]");
            }

            if (entry->has_control_gear && entry->has_input_device) {
                shell_printf(", \"kind\": \"hybrid\"");
                if (entry->has_instance_count) {
                    shell_printf(", \"instance_count\": %u",
                           (unsigned)entry->instance_count);
                }
            } else if (entry->has_input_device) {
                shell_printf(", \"kind\": \"input_device\"");
                if (entry->has_instance_count) {
                    shell_printf(", \"instance_count\": %u",
                           (unsigned)entry->instance_count);
                }
            } else if (entry->has_control_gear) {
                shell_printf(", \"kind\": \"control_gear\"");
            } else {
                shell_printf(", \"kind\": \"unknown\"");
            }

            if (has_input_cache) {
                uint8_t count =
                    dali_discovery_input_visible_instance_count(&cached_input);
                shell_printf(", \"instances\": [");
                for (uint8_t instance = 0u; instance < count; instance++) {
                    const DaliInputInstanceInfo *info =
                        &cached_input.device.instances[instance];
                    DaliError type_err = cached_input.instance_type_errors[instance];

                    if (instance > 0u) {
                        shell_printf(", ");
                    }

                    shell_printf("{ \"instance\": %u", (unsigned)instance);
                    if (type_err == DALI_OK && info->has_type) {
                        shell_printf(", \"type\": %u", (unsigned)info->type);
                        shell_printf(", \"type_name\": \"%s\"",
                               dali_input_type_name(info->type));
                        shell_printf(", \"role\": \"%s\"",
                               dali_input_role_name(info->role));
                        shell_printf(", \"usable\": \"%s\"",
                               dali_input_usable_name(info->usable));
                        shell_printf(", \"source\": \"%s\"",
                               dali_input_role_source_name(info->role_source));
                        if (info->has_enabled) {
                            shell_printf(", \"enabled\": %s",
                                   info->enabled ? "true" : "false");
                        }
                        if (info->has_resolution) {
                            shell_printf(", \"resolution\": %u",
                                   (unsigned)info->resolution);
                        }
                        if (info->has_status) {
                            shell_printf(", \"status\": %u, \"status_hex\": \"0x%02X\"",
                                   (unsigned)info->status,
                                   (unsigned)info->status);
                        }
                        if (info->has_error) {
                            shell_printf(", \"error\": %s",
                                   dali_is_yes(info->error) ? "true" : "false");
                        }
                        if (info->has_event_scheme) {
                            shell_printf(", \"event_scheme\": %u",
                                   (unsigned)info->event_scheme);
                        }
                        if (info->has_event_priority) {
                            shell_printf(", \"event_priority\": %u",
                                   (unsigned)info->event_priority);
                        }
                        if (info->has_instance_groups) {
                            /* MASK slots as null, so the array keeps its slot
                             * positions: primary, group 1, group 2. */
                            shell_printf(", \"instance_groups\": [");
                            for (uint8_t slot = 0u;
                                 slot < DALI_INPUT_INSTANCE_GROUP_SLOTS; slot++) {
                                uint8_t g = info->instance_groups[slot];
                                if (g == DALI_INPUT_INSTANCE_GROUP_NONE) {
                                    shell_printf("%snull", slot > 0u ? ", " : "");
                                } else {
                                    shell_printf("%s%u", slot > 0u ? ", " : "",
                                           (unsigned)g);
                                }
                            }
                            shell_printf("]");
                        }
                    } else {
                        shell_printf(", \"query_error\": %d", (int)type_err);
                    }

                    DiagSensorValueCacheEntry cached_value;
                    if (shell_sensor_value_cache_lookup(addr,
                                                       instance,
                                                       &cached_value)) {
                        int value_width = (int)(cached_value.byte_count * 2u);
                        if (value_width <= 0) {
                            value_width = 2;
                        }
                        shell_printf(", \"latest_value\": {");
                        shell_printf(" \"result\": %d", (int)cached_value.result);
                        shell_printf(", \"timestamp_us\": %" PRIu32,
                               cached_value.timestamp_us);
                        shell_printf(", \"expected_bytes\": %u",
                               (unsigned)cached_value.expected_bytes);
                        shell_printf(", \"byte_count\": %u",
                               (unsigned)cached_value.byte_count);
                        shell_printf(", \"complete\": %s",
                               cached_value.complete ? "true" : "false");
                        shell_printf(", \"raw\": \"0x%0*" PRIX32 "\"",
                               value_width,
                               cached_value.value);
                        shell_printf(", \"raw_value\": %" PRIu32,
                               cached_value.value);
                        if (cached_value.has_resolution) {
                            shell_printf(", \"resolution\": %u",
                                   (unsigned)cached_value.resolution);
                        }
                        shell_printf(", \"byte_errors\": [%d, %d, %d, %d]",
                               (int)cached_value.byte_errors[0],
                               (int)cached_value.byte_errors[1],
                               (int)cached_value.byte_errors[2],
                               (int)cached_value.byte_errors[3]);
                        shell_printf(" }");
                    }
                    shell_printf(" }");
                }
                shell_printf("]");
            }
            shell_printf(" }");
        }
    }
    shell_printf("\r\n  ],\r\n");

    /*
     * Shared addresses, in each space. `devices` lists only addresses that
     * answered as one unit, so an address whose reply did not decode appears
     * nowhere else. contested_gear is dali_discovery_gear_address_contested(),
     * the one test every consumer that reserves a gear address uses: it holds
     * the undecodable addresses and the identity collisions both.
     */
    uint64_t contested_gear = 0u;
    uint64_t undecodable_device = 0u;
    if (has_inventory) {
        for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
            const DaliDiscoveryDeviceInfo *entry =
                dali_discovery_inventory_get(inventory, addr);
            if (entry == NULL) {
                continue;
            }
            if (dali_discovery_gear_address_contested(entry)) {
                contested_gear |= (uint64_t)1u << addr;
            }
            if (entry->has_undecodable_device_activity) {
                undecodable_device |= (uint64_t)1u << addr;
            }
        }
    }
    shell_printf("  ");
    dali_cli_print_json_address_list(&s_out, "contested_gear", contested_gear);
    shell_printf(",\r\n  ");
    dali_cli_print_json_address_list(&s_out, "undecodable_device", undecodable_device);
    shell_printf(",\r\n");

    shell_printf("  \"switches\": [\r\n");
    for (uint8_t i = 0u; i < mapping_count; i++) {
        const DiagSwitchMapping *mapping = &mappings[i];
        const DaliInputEvent *event = &mapping->event;
        if (!mapping->valid) {
            continue;
        }

        if (i > 0u) {
            shell_printf(",\r\n");
        }

        shell_printf("    { \"order\": %u", (unsigned)mapping->order);
        shell_print_event_json_fields(event);
        shell_printf(", \"raw\": \"0x%0*" PRIX32 "\"",
               shell_frame_hex_width(&event->raw),
               event->raw.data);
        shell_printf(", \"raw_bits\": %u", (unsigned)event->raw.bit_length);
        shell_printf(", \"first_seen_us\": %" PRIu32, mapping->first_seen_us);
        shell_printf(", \"seen_count\": %" PRIu32, mapping->seen_count);
        shell_printf(" }");
    }
    shell_printf("\r\n  ],\r\n");
    shell_print_capture_json();
    shell_printf("\r\n");
    shell_printf("}\r\n");
}

/* False, having said so, when nothing here dispatches. */
static bool shell_rules_read(const char *verb, DaliRuleSet *set, DaliRulesState *state)
{
    const DaliShellHooks *hooks = &s_session.hooks;
    if (hooks->rules_get == NULL || hooks->rules_apply == NULL || hooks->rules_keep == NULL) {
        shell_printf("%s: this firmware runs no dispatch rules\r\n", verb);
        return false;
    }
    hooks->rules_get(hooks->ctx, set, state);
    return true;
}

static void cmd_export_rules(void)
{
    DaliRuleSet    set;
    DaliRulesState state;
    if (shell_rules_read("export rules", &set, &state)) {
        dali_rules_print_json(&s_out, &set, &state);
    }
}

/* A position as the operator counts it, from 1; *out counts from 0. `what` is
 * the verb, which names what is counted. */
static bool shell_position(const char *what, const char *text, uint8_t limit, uint8_t *out)
{
    uint8_t n;
    if (limit == 0u) {
        shell_printf("%s: there are no %ss\r\n", what, what);
        return false;
    }
    if (!dali_cli_parse_u8(text, limit, &n) || n == 0u) {
        shell_printf("%s: '%s' is not a %s here; they are 1-%u\r\n", what, text, what,
                     (unsigned)limit);
        return false;
    }
    *out = (uint8_t)(n - 1u);
    return true;
}

static bool shell_rule_read(const DaliCliTokens *t, uint8_t first, DaliRule *out)
{
    DaliDispatchEntry entry;
    const char *why = NULL;
    uint8_t bad = 0u;
    if (!dali_rule_parse(t, first, &entry, &why, &bad)) {
        if (bad < t->count) {
            shell_printf("rule: '%s': %s\r\n", t->tok[bad], why);
        } else {
            shell_printf("rule: %s\r\n", why);
        }
        return false;
    }
    return dali_rule_pack(&entry, out);
}

/*
 * `rule`: edit what the integration does when a control device or a coupler
 * speaks. Every edit is made on a copy of the whole set and handed over in one
 * piece, so the bus never meets a half-made change, and runs from the next
 * event on. Nothing survives a restart until `rule save`.
 *
 * It is not behind the commissioning policy. A rule changes no gear, and what
 * it can send, `level` and `scene` can send already.
 */
static void cmd_rule(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_RULE);
    const DaliShellHooks *hooks = &s_session.hooks;
    const char *op = t->tok[1];
    /* add <rule> and set <n> <rule> check their own length, by parsing it. */
    const uint8_t want = strcmp(op, "move") == 0 ? 4u : strcmp(op, "remove") == 0 ? 3u : 2u;
    const bool takes_rule = strcmp(op, "add") == 0 || strcmp(op, "set") == 0;
    if (!dali_cli_has_subcommand(usage, op) || (!takes_rule && t->count != want) ||
        (strcmp(op, "set") == 0 && t->count < 3u)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    DaliRuleSet    set;
    DaliRulesState state;
    if (!shell_rules_read("rule", &set, &state)) {
        return;
    }

    if (strcmp(op, "list") == 0) {
        dali_rules_print(&s_out, &set, &state);
        return;
    }
    if (strcmp(op, "save") == 0) {
        if (!state.unsaved) {
            shell_printf("rule: nothing to save\r\n");
        } else if (hooks->rules_keep(hooks->ctx, DALI_RULES_SAVE)) {
            shell_printf("rule: %u saved; they run after a restart too\r\n",
                         (unsigned)set.count);
        } else {
            shell_printf("rule: not saved; the flash did not take them. They run until a "
                         "restart\r\n");
        }
        return;
    }
    if (strcmp(op, "revert") == 0 || strcmp(op, "forget") == 0) {
        bool forget = op[0] == 'f';
        if (forget ? !state.stored && !state.unsaved : !state.unsaved) {
            shell_printf("rule: nothing to %s\r\n", op);
            return;
        }
        if (!hooks->rules_keep(hooks->ctx, forget ? DALI_RULES_FORGET : DALI_RULES_REVERT)) {
            shell_printf("rule: %s failed; the rules are as they were\r\n", op);
            return;
        }
        hooks->rules_get(hooks->ctx, &set, &state);
        dali_rules_print(&s_out, &set, &state);
        return;
    }

    DaliRule rule;
    uint8_t at = set.count, to = 0u;
    if (strcmp(op, "add") == 0) {
        if (!shell_rule_read(t, 2u, &rule)) {
            return;
        }
        if (!dali_rules_insert(&set, at, &rule)) {
            shell_printf("rule: full; %u is the most\r\n", (unsigned)DALI_RULES_MAX);
            return;
        }
    } else {
        if (!shell_position("rule", t->tok[2], set.count, &at)) {
            return;
        }
        if (strcmp(op, "set") == 0) {
            if (!shell_rule_read(t, 3u, &rule)) {
                return;
            }
            dali_rules_replace(&set, at, &rule);
        } else if (strcmp(op, "move") == 0) {
            if (!shell_position("rule", t->tok[3], set.count, &to)) {
                return;
            }
            dali_rules_move(&set, at, to);
        } else {
            dali_rules_remove(&set, at);
        }
    }

    if (!hooks->rules_apply(hooks->ctx, &set)) {
        shell_printf("rule: not changed; the DALI task did not take it\r\n");
        return;
    }
    hooks->rules_get(hooks->ctx, &set, &state);
    dali_rules_print(&s_out, &set, &state);
}

/* NULL, having said so, when this build gives out no lights. */
static DaliLightList *shell_lights(const char *verb, DaliLightsState *state)
{
    const DaliShellHooks *hooks = &s_session.hooks;
    if (hooks->lights_edit == NULL || hooks->light_taken == NULL || hooks->lights_keep == NULL) {
        shell_printf("%s: this firmware has no lights to give out\r\n", verb);
        return NULL;
    }
    DaliLightList *list = hooks->lights_edit(hooks->ctx, state);
    if (list == NULL) {
        shell_printf("%s: no spare lights in this build; the YAML reserves them, with "
                     "'spares:' under a 'light:' entry\r\n", verb);
    }
    return list;
}

static void cmd_export_lights(void)
{
    DaliLightsState state;
    const DaliLightList *list = shell_lights("export lights", &state);
    if (list != NULL) {
        dali_lights_print_json(&s_out, list, &state, s_session.hooks.light_yaml_at,
                               s_session.hooks.light_taken, s_session.hooks.ctx);
    }
}

/*
 * `light`: set up the lights this device gives Home Assistant, without a build.
 *
 * Edits change a list and nothing else. `light save` stores it, and the next
 * start gives each light on it to one of the spares the YAML reserved: ESPHome
 * makes its entities once, before Home Assistant can ask for them.
 */
static void cmd_light(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_LIGHT);
    const DaliShellHooks *hooks = &s_session.hooks;
    const char *op = t->tok[1];
#define OP(name) (strcmp(op, name) == 0)
    const uint8_t least = OP("add") || OP("set") || OP("name") ? 4u : OP("remove") ? 3u : 2u;
    const bool open_ended = least == 4u;
    if (!dali_cli_has_subcommand(usage, op) || t->count < least ||
        (!open_ended && t->count != least)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    DaliLightsState state;
    DaliLightList *list = shell_lights("light", &state);
    if (list == NULL) {
        return;
    }

    if (OP("save") || OP("revert")) {
        bool save = OP("save");
        if (!state.unsaved) {
            shell_printf("light: nothing to %s\r\n", op);
        } else if (!hooks->lights_keep(hooks->ctx, save ? DALI_LIGHTS_SAVE : DALI_LIGHTS_REVERT)) {
            shell_printf("light: %s\r\n", save ? "not saved; the flash did not take them"
                                               : "revert failed");
        } else if (save) {
            (void)hooks->lights_edit(hooks->ctx, &state);
            shell_printf("light: %u saved%s\r\n", (unsigned)list->count,
                         state.needs_restart ? "; 'restart' puts them to use" : "");
        } else {
            (void)hooks->lights_edit(hooks->ctx, &state);
            dali_lights_print(&s_out, list, &state, hooks->light_yaml_at,
                              hooks->light_taken, hooks->ctx);
        }
        return;
    }

    if (!OP("list")) {
        uint8_t at = list->count;
        if (!OP("add") && !shell_position("light", t->tok[2], list->count, &at)) {
            return;
        }
        if (OP("remove")) {
            dali_lights_remove(list, at);
        } else {
            const char *why = NULL;
            DaliLightDef def;
            if (OP("add")) {
                DaliTarget target;
                if (!dali_cli_parse_target(t->tok[2], &target)) {
                    shell_printf("light: '%s': a light drives aN, gN or b\r\n", t->tok[2]);
                    return;
                }
                def = dali_light_def_for(target);
            } else {
                def = list->def[at];
            }
            if (OP("set")) {
                for (uint8_t i = 3u; i < t->count; i++) {
                    if (!dali_light_set_option(&def, t->tok[i], &why)) {
                        shell_printf("light: '%s': %s\r\n", t->tok[i], why);
                        return;
                    }
                }
            } else if (!dali_light_name_from(t, 3u, def.name, &why)) {
                shell_printf("light: %s\r\n", why);
                return;
            }

            const DaliLightDef *other = NULL;
            why = dali_lights_refuse(list, at, &def, &other);
            if (why != NULL) {
                shell_printf("light: %s%s%s\r\n", why, other != NULL ? ": " : "",
                             other != NULL ? other->name : "");
                return;
            }
            why = hooks->light_taken(hooks->ctx, &def);
            if (why != NULL) {
                shell_printf("light: %s\r\n", why);
                return;
            }
            dali_lights_put(list, at, &def);
        }
        (void)hooks->lights_edit(hooks->ctx, &state);
    }
    dali_lights_print(&s_out, list, &state, hooks->light_yaml_at,
                      hooks->light_taken, hooks->ctx);
#undef OP
}

/* `restart`: the way a saved light is put to use. An edit that was never saved
 * would be gone after it, so it asks to be told twice. */
static void cmd_restart(const DaliCliTokens *t)
{
    const DaliShellHooks *hooks = &s_session.hooks;
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_RESTART);
    if (t->count > 1u && !dali_cli_has_subcommand(usage, t->tok[1])) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }
    if (hooks->restart == NULL) {
        shell_printf("restart: not from this shell\r\n");
        return;
    }
    if (t->count == 1u) {
        DaliRuleSet     set;
        DaliRulesState  rules = { 0 };
        DaliLightsState lights = { 0 };
        if (hooks->rules_get != NULL) {
            hooks->rules_get(hooks->ctx, &set, &rules);
        }
        if (hooks->lights_edit != NULL) {
            (void)hooks->lights_edit(hooks->ctx, &lights);
        }
        if (rules.unsaved || lights.unsaved) {
            shell_printf("restart: the %s changed and not saved; save them, or lose them with "
                         "'restart now'\r\n",
                         rules.unsaved && lights.unsaved ? "rules and the lights are"
                         : rules.unsaved                 ? "rules are"
                                                         : "lights are");
            return;
        }
    }
    shell_printf("restart: restarting\r\n");
    hooks->restart(hooks->ctx);
}

static void cmd_export(const DaliCliTokens *t)
{
    if (!dali_cli_has_subcommand(dali_cli_command_for_id(DALI_CLI_CMD_EXPORT),
                                 t->tok[1])) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_EXPORT));
        return;
    }

    if (strcmp(t->tok[1], "config") == 0) {
        cmd_export_config();
    } else if (strcmp(t->tok[1], "rules") == 0) {
        cmd_export_rules();
    } else if (strcmp(t->tok[1], "lights") == 0) {
        cmd_export_lights();
    } else {
        cmd_export_inventory();
    }
}

static void cmd_bus(const DaliCliTokens *t)
{
    if (!dali_cli_has_subcommand(dali_cli_command_for_id(DALI_CLI_CMD_BUS),
                                 t->tok[1])) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_BUS));
        return;
    }

    uint8_t rx_level = 0u;
    DaliError rx_err = dali_phy_read_rx_level(&rx_level);
    shell_printf("bus check:\r\n");
    if (rx_err == DALI_OK) {
        shell_printf("  RX level: %u (%s)\r\n",
               (unsigned)rx_level,
               rx_level != 0u ? "idle-high candidate" : "active-low/stuck-low candidate");
    } else {
        shell_printf("  RX level: unavailable (ERR %s)\r\n", shell_err(rx_err));
    }
    shell_printf("  scheduler: %s\r\n",
           shell_sched_state_name(dali_sched_state()));
    shell_printf("  last RX: %s\r\n", s_has_last_rx_frame ? "yes" : "none");
    if (s_has_last_rx_frame) {
        shell_print_frame("    ", &s_last_rx_frame);
    }
    shell_printf("  event queue: %u queued, %" PRIu32 " dropped\r\n",
           (unsigned)shell_event_queue_count_snapshot(),
           shell_event_queue_dropped_snapshot());

    uint32_t capture_dropped = 0u;
    bool capture_enabled = false;
    uint8_t capture_count =
        shell_capture_snapshot(NULL, 0u, &capture_dropped, &capture_enabled);
    shell_printf("  capture: %s, %u records, %" PRIu32 " dropped\r\n",
           capture_enabled ? "on" : "off",
           (unsigned)capture_count,
           capture_dropped);
    shell_printf("  stats: malformed=%" PRIu32 ", rx_activity=%" PRIu32
           ", timeouts=%" PRIu32 "\r\n",
           g_dali_stats.malformed_frames,
           g_dali_stats.reply_rx_activity,
           g_dali_stats.reply_timeouts);
    shell_printf("         ignored=%" PRIu32 " (early=%" PRIu32 " late=%" PRIu32
           "), bus_idle_failures=%" PRIu32 "\r\n",
           g_dali_stats.rx_ignored_outside_reply,
           g_dali_stats.rx_reply_early,
           g_dali_stats.rx_reply_late,
           g_dali_stats.bus_idle_failures);
}

static void cmd_smoke(const DaliCliTokens *t)
{
    uint8_t addr;
    if (!dali_cli_parse_short_addr(t->tok[1], &addr)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_SMOKE));
        return;
    }

    DaliTarget target = {
        .type = DALI_ADDR_SHORT,
        .address = addr,
    };
    uint8_t pass = 0u;
    uint8_t fail = 0u;
    uint8_t skip = 0u;

    shell_printf("smoke %u: query-only diagnostic pass\r\n", (unsigned)addr);

    DaliFrame status_reply = {0u, 0u};
    DaliError err = shell_query_status(target, &status_reply);
    if (err == DALI_OK) {
        uint8_t status = (uint8_t)(status_reply.data & 0xFFu);
        shell_printf("  status: PASS 0x%02X\r\n", (unsigned)status);
        pass++;

        DaliDiscoveryInventory *inventory = &s_inventory_scratch;
        if (!shell_inventory_snapshot(inventory)) {
            (void)dali_discovery_inventory_reset(inventory);
            inventory->valid = true;
        }
        if (dali_discovery_inventory_store_status(inventory, addr, status) == DALI_OK) {
            shell_inventory_replace(inventory);
        }
    } else {
        shell_printf("  status: ERR %s\r\n", shell_err(err));
        fail++;
    }

    struct {
        const char   *name;
        DaliCommandId id;
    } queries[] = {
        { "version",      DALI_CMD_QUERY_VERSION_NUMBER },
        { "device-type",  DALI_CMD_QUERY_DEVICE_TYPE },
        { "actual-level", DALI_CMD_QUERY_ACTUAL_LEVEL },
    };

    for (uint8_t i = 0u; i < (uint8_t)(sizeof(queries) / sizeof(queries[0])); i++) {
        uint8_t value = 0u;
        err = shell_query_u8(target, queries[i].id, 0u, &value);
        if (err == DALI_OK) {
            shell_printf("  %s: PASS %u (0x%02X)\r\n",
                   queries[i].name,
                   (unsigned)value,
                   (unsigned)value);
            pass++;
        } else if (err == DALI_ERR_TIMEOUT) {
            shell_printf("  %s: timeout/skip\r\n", queries[i].name);
            skip++;
        } else {
            shell_printf("  %s: ERR %s\r\n", queries[i].name, shell_err(err));
            fail++;
        }
    }

    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliDiscoveryInputDevice input;
    err = dali_discovery_query_input_device(&transport, addr, &input);
    if (err == DALI_OK) {
        shell_printf("  input instances: PASS %u\r\n",
               (unsigned)input.device.instance_count);
        pass++;
        shell_input_cache_store(&input);

        DaliDiscoveryInventory *inventory = &s_inventory_scratch;
        if (!shell_inventory_snapshot(inventory)) {
            (void)dali_discovery_inventory_reset(inventory);
            inventory->valid = true;
        }
        if (dali_discovery_inventory_update_input_device(inventory, &input) == DALI_OK) {
            shell_inventory_replace(inventory);
        }

        uint8_t count = dali_discovery_input_visible_instance_count(&input);
        for (uint8_t instance = 0u; instance < count; instance++) {
            if (input.instance_type_errors[instance] == DALI_OK) {
                shell_sensor_poll_instance(addr, &input.device.instances[instance]);
            }
        }
    } else if (err == DALI_ERR_TIMEOUT) {
        shell_printf("  input instances: timeout/skip\r\n");
        skip++;
    } else {
        shell_printf("  input instances: ERR %s\r\n", shell_err(err));
        fail++;
    }

    shell_printf("smoke %u: pass=%u fail=%u skip=%u\r\n",
           (unsigned)addr,
           (unsigned)pass,
           (unsigned)fail,
           (unsigned)skip);
}

static void cmd_identify(const DaliCliTokens *t)
{
    uint8_t addr;
    DaliTarget target;
    DaliFrame max_frame;
    DaliFrame min_frame;

    if (!dali_cli_parse_short_addr(t->tok[1], &addr)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_IDENTIFY));
        return;
    }

    target = (DaliTarget){ .type = DALI_ADDR_SHORT, .address = addr };
    if (dali_control_build_recall_max(target, &max_frame) != DALI_OK ||
        dali_control_build_recall_min(target, &min_frame) != DALI_OK) {
        shell_printf("identify: invalid address\r\n");
        return;
    }

    /*
     * Read the level to come back to before changing it. The blink ends on
     * RECALL MIN LEVEL, so without this every identify left the lamp at min,
     * whatever it had been. MASK is the gear saying it has no level to give,
     * which is no more use here than silence.
     */
    uint8_t         before     = 0u;
    const DaliError before_err = shell_query_u8(target, DALI_CMD_QUERY_ACTUAL_LEVEL,
                                                0u, &before);
    const bool      restorable = before_err == DALI_OK &&
                                 before != DALI_DAPC_MASK_LEVEL;
    if (!restorable) {
        shell_printf("identify: level before unreadable (%s); a%u will be left "
                     "at min\r\n",
                     before_err == DALI_OK ? "MASK" : shell_err(before_err),
                     (unsigned)addr);
    }

    shell_printf("Blinking addr %u between min and max for %u seconds.\r\n",
           (unsigned)addr,
           (unsigned)((SHELL_IDENTIFY_CYCLES * SHELL_IDENTIFY_STEP_MS * 2u) / 1000u));

    DaliError err = DALI_OK;
    for (uint8_t i = 0u; i < SHELL_IDENTIFY_CYCLES; i++) {
        err = shell_send_no_reply(&max_frame, false);
        if (err != DALI_OK) {
            shell_printf("identify: max ERR %s\r\n", shell_err(err));
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(SHELL_IDENTIFY_STEP_MS));

        err = shell_send_no_reply(&min_frame, false);
        if (err != DALI_OK) {
            shell_printf("identify: min ERR %s\r\n", shell_err(err));
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(SHELL_IDENTIFY_STEP_MS));
    }

    if (!restorable) {
        if (err == DALI_OK) {
            shell_printf("identify: done\r\n");
        }
        return;
    }

    /*
     * Put the level back even when the blink stopped early. An abort means the
     * front end went away mid-blink, which is exactly when nobody is left to
     * do it by hand, so this frame goes out through the abort-exempt path the
     * discovery cleanup uses. OFF for 0, DAPC for anything else: DAPC fades at
     * the gear's own fade time, and DALI has no instant way to reach an
     * arbitrary level.
     */
    const char *done = err == DALI_OK ? "done, " : "";
    DaliFrame   restore_frame;
    DaliError   restore_err = before == 0u
                            ? dali_control_build_off(target, &restore_frame)
                            : dali_control_build_dapc(target, before, &restore_frame);
    if (restore_err == DALI_OK) {
        restore_err = shell_sched_sync_impl(&restore_frame, false, 0u, false,
                                            NULL, false);
    }
    if (before == 0u) {
        if (restore_err == DALI_OK) {
            shell_printf("identify: %sswitched off again\r\n", done);
        } else {
            shell_printf("identify: switching off again ERR %s\r\n",
                         shell_err(restore_err));
        }
    } else if (restore_err == DALI_OK) {
        shell_printf("identify: %slevel %u restored\r\n", done, (unsigned)before);
    } else {
        shell_printf("identify: restoring level %u ERR %s\r\n",
                     (unsigned)before, shell_err(restore_err));
    }
}

/* ---------------------------------------------------------------------------
 * Named tables
 * --------------------------------------------------------------------------*/

static void cmd_list(const DaliCliTokens *t)
{
    DaliCliTableId table;
    if (!dali_cli_table_find(t->tok[1], &table)) {
        shell_printf("list: unknown table '%s'\r\n", t->tok[1]);
        dali_cli_print_table_names(&s_out);
        return;
    }
    dali_cli_print_table(&s_out, table);
}

/*
 * Emit every table dali_cli.h exposes as one JSON object.
 *
 * This exists for a client-side line editor. Completion, hints, and argument
 * checking in a wrapper are otherwise a second copy of these tables, written in
 * another language, that drifts the first time a verb gains an argument. Asking
 * the firmware what it accepts means the client is wrong only when the
 * firmware is.
 *
 * The JSON is written by dali_cli_print_schema(), in full chunks: a write per
 * character made every interactive TCP session open with 6,660 sends.
 */
static void cmd_schema(void)
{
    dali_cli_print_schema(&s_out,
                          (s_session.policy & DALI_SHELL_ALLOW_COMMISSION) != 0u,
                          (s_session.policy & DALI_SHELL_ALLOW_RESET) != 0u);
}

/* ---------------------------------------------------------------------------
 * Memory
 * --------------------------------------------------------------------------*/

#define SHELL_MEMREAD_MAX_BYTES 32u

static void cmd_memread(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_MEMREAD);
    uint8_t addr;
    uint8_t bank;
    uint8_t offset;
    uint8_t count = 1u;

    if (!dali_cli_parse_short_addr(t->tok[1], &addr) ||
        !dali_cli_parse_u8(t->tok[2], 255u, &bank) ||
        !dali_cli_parse_u8(t->tok[3], 255u, &offset) ||
        (t->count == 5u &&
         (!dali_cli_parse_u8(t->tok[4], SHELL_MEMREAD_MAX_BYTES, &count) || count == 0u))) {
        dali_cli_print_usage(&s_out, usage);
        shell_printf("       count 1-%u; the block must end at offset 255\r\n",
               (unsigned)SHELL_MEMREAD_MAX_BYTES);
        return;
    }
    if ((unsigned)offset + (unsigned)count > 256u) {
        shell_printf("memread: bank %u has no location 0x%02X\r\n",
               (unsigned)bank, (unsigned)((unsigned)offset + count - 1u));
        return;
    }

    uint8_t buf[SHELL_MEMREAD_MAX_BYTES];
    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliError err = dali_memory_read_bytes(&transport, addr, bank, offset, buf, count);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, "memread", err);
        return;
    }

    shell_printf("memread %u:\r\n", (unsigned)addr);
    for (uint8_t i = 0u; i < count; i += 8u) {
        uint8_t chunk = (uint8_t)(count - i);
        if (chunk > 8u) { chunk = 8u; }
        dali_cli_print_memory_block(&s_out, bank, (uint8_t)(offset + i), &buf[i], chunk);
    }
}

static void shell_print_hex_bytes(const char *label, const uint8_t *data, uint8_t count)
{
    shell_printf("  %s:", label);
    for (uint8_t i = 0u; i < count; i++) {
        shell_printf(" %02X", (unsigned)data[i]);
    }
    shell_printf("\r\n");
}

static void cmd_meminfo(const DaliCliTokens *t)
{
    uint8_t addr;
    if (!dali_cli_parse_short_addr(t->tok[1], &addr)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_MEMINFO));
        return;
    }

    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliMemoryBank0Identity identity;
    DaliError err = dali_memory_read_bank0_identity(&transport, addr, &identity);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, "meminfo", err);
        return;
    }

    shell_printf("meminfo %u (control gear, bank 0):\r\n", (unsigned)addr);
    shell_print_hex_bytes("GTIN          ", identity.gtin, DALI_MEMORY_BANK0_GTIN_LEN);
    shell_printf("  firmware      : %u.%u\r\n",
           (unsigned)identity.fw_major, (unsigned)identity.fw_minor);
    shell_print_hex_bytes("identification", identity.serial,
                         DALI_MEMORY_BANK0_IDENTIFICATION_LEN);
    shell_printf("  hardware      : %u.%u\r\n",
           (unsigned)identity.hw_major, (unsigned)identity.hw_minor);
}

/*
 * The control-device counterpart of meminfo. Separate verb, not a flag, for the
 * same reason devmem is separate from memread: it addresses a different unit.
 * A physical device answering in both spaces reports a Bank 0 per space, and on
 * the bus this was written against those differed in both GTIN and
 * identification number — so `meminfo 0` and `devinfo 0` are two questions about
 * two devices, not one question asked twice.
 */
static void cmd_devinfo(const DaliCliTokens *t)
{
    uint8_t addr;
    if (!dali_cli_parse_short_addr(t->tok[1], &addr)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_DEVINFO));
        return;
    }

    DaliDiscoveryTransport transport = shell_discovery_transport();
    DaliMemoryBank0Identity identity;
    DaliError err = dali_memory_read_device_bank0_identity(&transport, addr, &identity);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, "devinfo", err);
        return;
    }

    shell_printf("devinfo %u (control device, bank 0):\r\n", (unsigned)addr);
    shell_print_hex_bytes("GTIN          ", identity.gtin, DALI_MEMORY_BANK0_GTIN_LEN);
    shell_printf("  firmware      : %u.%u\r\n",
           (unsigned)identity.fw_major, (unsigned)identity.fw_minor);
    shell_print_hex_bytes("identification", identity.serial,
                         DALI_MEMORY_BANK0_IDENTIFICATION_LEN);
    shell_printf("  hardware      : %u.%u\r\n",
           (unsigned)identity.hw_major, (unsigned)identity.hw_minor);
}

/*
 * Part 103 control devices use different DTR and memory opcodes than Part 102
 * control gear, so they get their own verb rather than a flag on memread. A
 * bank 0 write is refused by the builder: bank 0 is read-only.
 */
static void cmd_devmem(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_DEVMEM);
    bool is_write = strcmp(t->tok[1], "write") == 0;
    uint8_t addr;
    uint8_t bank;
    uint8_t offset;

    if (!dali_cli_has_subcommand(usage, t->tok[1]) ||
        !dali_cli_parse_short_addr(t->tok[2], &addr) ||
        !dali_cli_parse_u8(t->tok[3], 255u, &bank) ||
        !dali_cli_parse_u8(t->tok[4], 255u, &offset)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    DaliSequence seq;
    DaliSequenceResult result;
    DaliError err;

    if (is_write) {
        uint8_t value;
        if (t->count != 6u || !dali_cli_parse_u8(t->tok[5], 255u, &value)) {
            shell_printf("usage: devmem write <addr> <bank> <offset> <value>\r\n");
            return;
        }
        /*
         * Gated as the Part 102 memory writes are: WRITE MEMORY LOCATION is
         * among the specials a session without DALI_SHELL_ALLOW_COMMISSION is
         * refused. A control device's memory holds its configuration, and a
         * wrong byte in a vendor bank is not something a read can undo.
         */
        if (!shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION, "devmem write")) {
            return;
        }
        err = dali_memory_build_control_device_write_sequence(addr, bank, offset,
                                                             value, &seq);
        if (err != DALI_OK) {
            dali_cli_print_error(&s_out, "devmem write", err);
            return;
        }
        err = shell_sched_sequence_sync(&seq, &result);
        shell_print_sequence_result("devmem write", err, &result);
        if (err == DALI_OK) {
            shell_printf("devmem write: queued and transmitted; not read back\r\n");
        }
        return;
    }

    uint8_t count = 1u;
    if (t->count == 6u &&
        (!dali_cli_parse_u8(t->tok[5], DALI_MEMORY_MAX_SEQUENCE_READ_BYTES, &count) ||
         count == 0u)) {
        shell_printf("usage: devmem read <addr> <bank> <offset> [1-%u]\r\n",
               (unsigned)DALI_MEMORY_MAX_SEQUENCE_READ_BYTES);
        return;
    }
    if ((unsigned)offset + (unsigned)count > 256u) {
        shell_printf("devmem read: bank %u has no location 0x%02X\r\n",
               (unsigned)bank, (unsigned)((unsigned)offset + count - 1u));
        return;
    }

    err = dali_memory_build_control_device_read_sequence(addr, bank, offset,
                                                         count, &seq);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, "devmem read", err);
        return;
    }

    err = shell_sched_sequence_sync(&seq, &result);
    if (err != DALI_OK) {
        shell_print_sequence_result("devmem read", err, &result);
        return;
    }

    uint8_t buf[DALI_MEMORY_MAX_SEQUENCE_READ_BYTES];
    err = dali_memory_read_from_sequence(&result, count, buf);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, "devmem read", err);
        return;
    }

    shell_printf("devmem read %u:\r\n", (unsigned)addr);
    dali_cli_print_memory_block(&s_out, bank, offset, buf, count);
}

/*
 * dtrcheck — load a control-device DTR and read it straight back.
 *
 * A DTR load produces no backward frame, so nothing otherwise confirms that a
 * control device accepted one. That matters when a device's configuration
 * writes appear to do nothing: this separates "the DTR never took the value"
 * from "the command that consumes it was ignored". Both frames go out as one
 * sequence, so no other locally scheduled DTR write can land between them.
 */
/*
 * quiescent on|off <addr|all>
 *
 * Part 103 device-level START/STOP QUIESCENT MODE. Both are send-twice, so the
 * frame goes to the scheduler once with send_twice set rather than being
 * enqueued twice — the pair has to land inside the 100 ms window with nothing
 * between it.
 *
 * `all` is address byte 0xFF: every control device on the bus, which is the
 * form worth having, since the point is a quiet bus rather than one quiet
 * sensor. It reaches control devices only; control gear keeps working.
 *
 * The warning on `on` is not decoration. A quiesced device reports no events,
 * so anything driven by one — an occupancy light, a wall switch — stops
 * responding, and the operator gets no feedback that the bus went quiet on
 * purpose. Nothing in this project tracks the state or releases it on exit.
 */
static void cmd_quiescent(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_QUIESCENT);
    bool enable;

    if (strcmp(t->tok[1], "on") == 0) {
        enable = true;
    } else if (strcmp(t->tok[1], "off") == 0) {
        enable = false;
    } else {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    DaliFrame frame;
    DaliError err;
    bool      all = strcmp(t->tok[2], "all") == 0;
    uint8_t   addr = 0u;

    if (all) {
        err = dali_input_build_quiescent_mode_broadcast(enable, &frame);
    } else if (dali_cli_parse_short_addr(t->tok[2], &addr)) {
        err = dali_input_build_quiescent_mode(addr, enable, &frame);
    } else {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, "quiescent", err);
        return;
    }

    err = shell_send_no_reply(&frame, true);
    shell_print_tx_result("quiescent", err);

    if (err == DALI_OK && enable) {
        shell_printf("quiescent: control device%s will report no events until "
                     "'quiescent off %s'\r\n",
                     all ? "s" : "", all ? "all" : t->tok[2]);
    }
}

/* ---------------------------------------------------------------------------
 * backup / restore
 *
 * The pair exists so commissioning is survivable. A commissioning run destroys
 * short addresses and nothing else, and the Bank 0 identification number is the
 * one property of a unit no addressing operation can change — so a snapshot
 * taken beforehand is enough to put every address back afterwards, using
 * ordinary addressed SET SHORT ADDRESS commands rather than a second walk.
 *
 * `restore` deliberately opens no initialise window. Nothing it sends can leave
 * the bus in a state that needs terminating, which is what makes it safe to run
 * on a live installation and safe to interrupt half way.
 * --------------------------------------------------------------------------*/

static DaliSnapshot s_backup;
static bool         s_backup_valid;
/* True when the in-RAM backup came from flash rather than from a `backup save`
 * in this session. Reported so an operator knows whether it describes the bus
 * as it is now or as it was before the last reboot. */
static bool         s_backup_from_storage;
static uint8_t      s_backup_blob[DALI_SNAPSHOT_BLOB_MAX];

/*
 * `backup import` staging.
 *
 * A full snapshot encodes to DALI_SNAPSHOT_BLOB_MAX bytes, which is 6416 hex
 * characters against a DALI_SHELL_LINE_MAX of 80 and a token limit of 31. A
 * blob therefore cannot arrive on one line however it is spelled, so import is
 * a short mode: `begin`, some number of chunk lines, `end`.
 *
 * The staging buffer is s_backup_blob itself rather than a second one, because
 * a spare 3208 bytes to hold a copy of something only one command at a time can
 * be using is not worth it. What that costs is an interlock: every other path
 * that writes s_backup_blob -- save, export, and the storage load restore()
 * goes through -- refuses while an import is open. That refusal is a feature
 * and not just a guard, because the alternative is a `backup save` typed in the
 * middle of a 107-line paste silently destroying it.
 *
 * s_backup itself is untouched until `end` decodes successfully, so an
 * abandoned import leaves the held backup exactly as it was.
 */
static bool     s_backup_import_active;
static uint32_t s_backup_import_len;

/*
 * Forward-declared with the `address` verb, which asks this before clearing a
 * short address: an entry anchored by an identification number is what makes
 * that reversible, because `restore` matches on the anchor and not on the
 * address. An entry without one is recorded and reported by `backup save`, but
 * it can never be matched to anything on a bus, so it is not an undo.
 */
static bool shell_backup_can_restore(DaliSnapshotSpace space, uint8_t addr)
{
    if (!s_backup_valid) {
        return false;
    }
    for (uint8_t i = 0u; i < s_backup.entry_count; i++) {
        const DaliSnapshotEntry *entry = &s_backup.entries[i];
        if (entry->space == space &&
            entry->short_address == addr &&
            entry->has_identification &&
            !dali_snapshot_identification_is_null(entry->identification)) {
            return true;
        }
    }
    return false;
}

/* 15 bytes is 30 hex characters: one token, two to a line. */
#define SHELL_BACKUP_IMPORT_CHUNK_BYTES  15u
#define SHELL_BACKUP_IMPORT_LINE_CHUNKS  2u

/* True, having said so, when `verb` must not run because an import is open. */
static bool shell_backup_import_blocks(const char *verb)
{
    if (!s_backup_import_active) {
        return false;
    }
    shell_printf("%s: a 'backup import' is open (%u byte(s) so far); finish it "
                 "with 'backup import end' or discard it with 'backup import "
                 "abort'\r\n",
           verb, (unsigned)s_backup_import_len);
    return true;
}

static void shell_backup_load_from_storage(void)
{
    if (s_backup_valid || s_session.hooks.snapshot_load == NULL) {
        return;
    }

    uint32_t len = (uint32_t)sizeof(s_backup_blob);
    if (!s_session.hooks.snapshot_load(s_session.hooks.ctx, s_backup_blob, &len)) {
        return;
    }
    if (dali_snapshot_decode(&s_backup, s_backup_blob, len) != DALI_OK) {
        shell_printf("backup: stored snapshot did not decode; ignoring it\r\n");
        s_backup_valid = false;
        return;
    }
    s_backup_valid        = true;
    s_backup_from_storage = true;
}

/*
 * Top up any Bank 0 identity the scan did not capture, in both address spaces.
 *
 * Discovery reads these already; this re-tries the ones that failed, because a
 * backup or a plan is only as good as its anchors and a single missed read is
 * the difference between a unit that can be put back and one that cannot. Each
 * space is read from its own Bank 0 and neither substitutes for the other.
 *
 * A gear address whose identity collided during the walk is retried too, and a
 * read that decodes here withdraws the collision: two units cannot give one
 * identification number, so the walk's two collisions were something else.
 */
static void shell_fill_missing_identities(DaliDiscoveryInventory       *inventory,
                                          const DaliDiscoveryTransport *transport)
{
    for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
        DaliDiscoveryDeviceInfo *entry = &inventory->devices[addr];
        if (!entry->present) {
            continue;
        }

        DaliMemoryBank0Identity identity;
        if (entry->has_control_gear && !entry->has_identity &&
            dali_memory_read_bank0_identity(transport, addr, &identity) == DALI_OK) {
            (void)dali_discovery_inventory_store_identity(inventory, addr, &identity);
        }
        if (entry->has_input_device && !entry->has_device_identity &&
            dali_memory_read_device_bank0_identity(transport, addr,
                                                   &identity) == DALI_OK) {
            entry->has_device_identity = true;
            entry->device_identity     = identity;
        }
    }
}

typedef struct {
    uint8_t devices;    /* device entries whose instances were read */
    uint8_t recorded;   /* instances now in the backup */
    uint8_t dropped;    /* read, but past DALI_SNAPSHOT_MAX_INSTANCES */
    uint8_t unread;     /* did not answer QUERY INSTANCE TYPE */
} ShellInstanceRecordCounts;

/*
 * Read and record the settings of every instance of every control device the
 * snapshot just recorded, eleven-odd queries each. Called with the bus claimed.
 * A device the scan saw without an instance count is skipped; one that answers
 * fewer instances than it claims has the rest counted as unread.
 */
static void shell_backup_record_instances(const DaliDiscoveryInventory *inventory,
                                          const DaliDiscoveryTransport *transport,
                                          ShellInstanceRecordCounts    *counts)
{
    for (uint8_t e = 0u; e < s_backup.entry_count; e++) {
        const DaliSnapshotEntry *entry = &s_backup.entries[e];
        if (entry->space != DALI_SNAPSHOT_SPACE_DEVICE) {
            continue;
        }
        const DaliDiscoveryDeviceInfo *device =
            dali_discovery_inventory_get(inventory, entry->short_address);
        if (device == NULL || !device->has_instance_count) {
            continue;
        }
        const uint8_t count = device->instance_count < DALI_INSTANCE_COUNT
                                  ? device->instance_count
                                  : (uint8_t)DALI_INSTANCE_COUNT;
        counts->devices++;

        for (uint8_t instance = 0u; instance < count; instance++) {
            DaliInstanceSettings settings;
            DaliError err = dali_restore_read_instance_settings(
                transport, entry->short_address, instance, &settings);
            if (err != DALI_OK) {
                counts->unread++;
                continue;
            }
            err = dali_snapshot_add_instance(&s_backup, e, instance, &settings);
            if (err == DALI_OK) {
                counts->recorded++;
            } else if (err == DALI_ERR_FULL) {
                counts->dropped++;
            } else {
                counts->unread++;
            }
        }
    }
}

static void shell_backup_report_instances(const char                      *verb,
                                          const ShellInstanceRecordCounts *counts)
{
    if (counts->devices == 0u) {
        return;
    }
    shell_printf("%s: recorded the settings of %u instance(s) on %u control "
                 "device(s)\r\n",
                 verb, (unsigned)counts->recorded, (unsigned)counts->devices);
    if (counts->dropped > 0u) {
        shell_printf("%s: %u more instance(s) NOT recorded: a backup holds at most "
                     "%u\r\n",
                     verb, (unsigned)counts->dropped,
                     (unsigned)DALI_SNAPSHOT_MAX_INSTANCES);
    }
    if (counts->unread > 0u) {
        shell_printf("%s: %u instance(s) did not answer and are NOT recorded; "
                     "'instances <addr>' shows which\r\n",
                     verb, (unsigned)counts->unread);
    }
}

static void shell_backup_print_entry(const DaliSnapshotEntry *entry)
{
    shell_printf("  %s %s%u:",
           dali_restore_space_name(entry->space),
           entry->space == DALI_SNAPSHOT_SPACE_GEAR ? "a" : "d",
           (unsigned)entry->short_address);
    if (entry->has_identification) {
        shell_printf(" id=");
        for (uint8_t i = 0u; i < DALI_MEMORY_BANK0_IDENTIFICATION_LEN; i++) {
            shell_printf("%02X", (unsigned)entry->identification[i]);
        }
    } else {
        shell_printf(" id=unknown");
    }
    if (entry->has_groups) {
        shell_printf(" groups=0x%04X", (unsigned)entry->groups);
    }
    shell_printf("\r\n");
}

/* The recorded instances of the device entry at `entry_index`, under it. */
static void shell_backup_print_instances_of(uint8_t entry_index)
{
    for (uint8_t i = 0u; i < s_backup.instance_count; i++) {
        const DaliSnapshotInstance *inst = &s_backup.instances[i];
        if (inst->entry_index != entry_index) {
            continue;
        }
        shell_printf("    instance %u: ", (unsigned)inst->instance);
        shell_print_instance_settings(&inst->settings);
        shell_printf("\r\n");
    }
}

/*
 * `backup import` -- the inverse of `backup export`, and the reason the export
 * is worth printing at all.
 *
 * The native CLI has no persistent store (its session declares no snapshot
 * hooks), so there a saved backup lives until reboot and an exported copy was
 * until now a one-way trip: the surface that is allowed to de-address a bus was
 * the one that could not put a kept backup back. The two verbs are now a pair,
 * and `backup export` prints exactly the lines this accepts, so restoring from
 * a file is a paste rather than a transcription.
 */
static void cmd_backup_import(const DaliCliTokens *t, const DaliCliCommandSpec *usage)
{
    if (t->count < 3u) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    if (strcmp(t->tok[2], "begin") == 0) {
        if (t->count != 3u) {
            dali_cli_print_usage(&s_out, usage);
            return;
        }
        s_backup_import_active = true;
        s_backup_import_len    = 0u;
        shell_printf("backup import: open; send the hex lines, then "
                     "'backup import end'\r\n");
        return;
    }

    if (strcmp(t->tok[2], "abort") == 0) {
        if (t->count != 3u) {
            dali_cli_print_usage(&s_out, usage);
            return;
        }
        if (!s_backup_import_active) {
            shell_printf("backup import: nothing to abort\r\n");
            return;
        }
        shell_printf("backup import: discarded %u byte(s); the held backup is "
                     "unchanged\r\n", (unsigned)s_backup_import_len);
        s_backup_import_active = false;
        s_backup_import_len    = 0u;
        return;
    }

    if (!s_backup_import_active) {
        shell_printf("backup import: not open; start with 'backup import "
                     "begin'\r\n");
        return;
    }

    if (strcmp(t->tok[2], "end") == 0) {
        if (t->count != 3u) {
            dali_cli_print_usage(&s_out, usage);
            return;
        }

        const uint32_t len = s_backup_import_len;
        s_backup_import_active = false;
        s_backup_import_len    = 0u;

        if (len == 0u) {
            shell_printf("backup import: no bytes received; the held backup is "
                         "unchanged\r\n");
            return;
        }

        /*
         * Straight into s_backup. dali_snapshot_decode() validates the whole
         * blob before writing anything, so a rejected paste leaves whatever was
         * held in place -- which is the case that matters, because the operator
         * importing one is usually about to commission.
         */
        DaliError err = dali_snapshot_decode(&s_backup, s_backup_blob, len);
        if (err != DALI_OK) {
            shell_printf("backup import: %u byte(s) did not decode (%s); the "
                         "held backup is unchanged\r\n",
                   (unsigned)len, shell_err(err));
            /* Named, because it is the one refusal an operator will meet
             * with a blob that was valid when it was exported. */
            if (len > 4u && memcmp(s_backup_blob, "DBK1", 4u) == 0 &&
                s_backup_blob[4] == 1u) {
                shell_printf("backup import: it is a version-1 backup, from "
                             "before instance settings were recorded; take a "
                             "new one with 'backup save'\r\n");
            }
            return;
        }

        s_backup_valid        = true;
        s_backup_from_storage = false;

        uint8_t unanchored = 0u;
        for (uint8_t i = 0u; i < s_backup.entry_count; i++) {
            if (!s_backup.entries[i].has_identification) {
                unanchored++;
            }
        }

        shell_printf("backup import: %u entr%s and %u instance setting(s) from "
                     "%u byte(s)\r\n",
               (unsigned)s_backup.entry_count,
               s_backup.entry_count == 1u ? "y" : "ies",
               (unsigned)s_backup.instance_count,
               (unsigned)len);
        if (unanchored > 0u) {
            shell_printf("backup import: %u entr%s %s no identification "
                         "number and cannot be restored\r\n",
                   (unsigned)unanchored,
                   unanchored == 1u ? "y" : "ies",
                   unanchored == 1u ? "has" : "have");
        }

        /*
         * Persist it for the same reason `backup save` does: an import is a
         * deliberate statement about what this device should put back, and it
         * should survive the reboot that a commissioning session may involve.
         */
        if (s_session.hooks.snapshot_save == NULL) {
            shell_printf("backup import: held in RAM only - this front end has "
                         "no persistent store\r\n");
        } else if (s_session.hooks.snapshot_save(s_session.hooks.ctx,
                                                 s_backup_blob, len)) {
            shell_printf("backup import: stored (%u bytes)\r\n", (unsigned)len);
        } else {
            shell_printf("backup import: could not be stored; held in RAM "
                         "only\r\n");
        }

        shell_printf("backup import: check it with 'backup status', then "
                     "'restore plan'\r\n");
        return;
    }

    /*
     * A chunk line. Every token on it must parse, and a token that does not
     * ends the import rather than being skipped: a blob missing 15 bytes in the
     * middle can still decode if the length happens to work out, and what it
     * decodes to is a plausible-looking snapshot that moves fixtures to the
     * wrong addresses.
     */
    for (uint8_t i = 2u; i < t->count; i++) {
        if (!dali_cli_parse_hex_bytes(t->tok[i], s_backup_blob,
                                      (uint32_t)sizeof(s_backup_blob),
                                      &s_backup_import_len)) {
            shell_printf("backup import: bad chunk '%s' after %u byte(s) - "
                         "import discarded, start again with 'backup import "
                         "begin'\r\n",
                   t->tok[i], (unsigned)s_backup_import_len);
            s_backup_import_active = false;
            s_backup_import_len    = 0u;
            return;
        }
    }
}

static void cmd_backup(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_BACKUP);

    if (strcmp(t->tok[1], "import") == 0) {
        cmd_backup_import(t, usage);
        return;
    }

    /* Everything below writes s_backup_blob, which an open import is using. */
    if (shell_backup_import_blocks("backup")) {
        return;
    }

    if (strcmp(t->tok[1], "status") == 0) {
        shell_backup_load_from_storage();
        if (!s_backup_valid) {
            shell_printf("backup: none held; run 'backup save'\r\n");
            if (s_session.hooks.snapshot_save == NULL) {
                shell_printf("backup: this front end has no persistent store, so a "
                             "saved backup lives only until reboot - keep a copy "
                             "with 'backup export'\r\n");
            }
            return;
        }
        shell_printf("backup: %u entr%s and %u instance setting(s), %s\r\n",
               (unsigned)s_backup.entry_count,
               s_backup.entry_count == 1u ? "y" : "ies",
               (unsigned)s_backup.instance_count,
               s_backup_from_storage ? "loaded from storage" : "saved this session");
        for (uint8_t i = 0u; i < s_backup.entry_count; i++) {
            shell_backup_print_entry(&s_backup.entries[i]);
            shell_backup_print_instances_of(i);
        }
        return;
    }

    if (strcmp(t->tok[1], "export") == 0) {
        shell_backup_load_from_storage();
        if (!s_backup_valid) {
            shell_printf("backup: none held; run 'backup save'\r\n");
            return;
        }
        uint32_t len = 0u;
        DaliError err = dali_snapshot_encode(&s_backup,
                                             s_backup_blob,
                                             (uint32_t)sizeof(s_backup_blob),
                                             &len);
        if (err != DALI_OK) {
            dali_cli_print_error(&s_out, "backup export", err);
            return;
        }
        /*
         * Printed as the `backup import` script that reproduces it, not as one
         * long hex line. `export inventory` already prints these facts in a
         * readable form; what this produces is meant to be fed back, and a full
         * blob is 6416 hex characters against an 80-character line -- so a
         * single line would have to be re-chunked by hand before it could be,
         * which is the transcription step the pair exists to avoid. Redirect it
         * to a file, paste the file back.
         */
        shell_printf("backup: %u byte(s); the lines below re-import it\r\n",
               (unsigned)len);
        shell_printf("backup import begin\r\n");

        uint32_t pos = 0u;
        while (pos < len) {
            shell_printf("backup import");
            for (uint8_t chunk = 0u;
                 chunk < SHELL_BACKUP_IMPORT_LINE_CHUNKS && pos < len;
                 chunk++) {
                uint32_t take = len - pos;
                if (take > SHELL_BACKUP_IMPORT_CHUNK_BYTES) {
                    take = SHELL_BACKUP_IMPORT_CHUNK_BYTES;
                }
                shell_printf(" ");
                for (uint32_t i = 0u; i < take; i++) {
                    shell_printf("%02X", (unsigned)s_backup_blob[pos + i]);
                }
                pos += take;
            }
            shell_printf("\r\n");
        }

        shell_printf("backup import end\r\n");
        return;
    }

    if (strcmp(t->tok[1], "save") != 0) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    DaliDiscoveryInventory *inventory = &s_inventory_scratch;
    DaliDiscoveryTransport  transport = shell_discovery_transport();
    uint8_t                 found     = 0u;

    if (!shell_bus_claim("backup")) {
        shell_printf("backup: bus busy\r\n");
        return;
    }

    shell_printf("backup: scanning\r\n");
    DaliDiscoveryScanResult scan_result;
    DaliError err = dali_discovery_scan_ex(inventory, &transport, NULL, NULL,
                                           &found, shell_scan_options(),
                                           &scan_result);
    shell_report_scan_quiescence("backup", &scan_result);
    if (err != DALI_OK) {
        shell_inventory_reset();
        shell_bus_release();
        shell_printf("backup: scan ERR %s\r\n", shell_err(err));
        return;
    }

    /*
     * A unit that will not give up an identity is recorded without one and named
     * below: an operator who cannot restore one fixture should learn it now,
     * not during the restore.
     */
    uint8_t unanchored = 0u;
    shell_fill_missing_identities(inventory, &transport);

    /*
     * Gear with no short address is invisible to the walk above: it answers
     * nothing addressed, so it is not in the inventory, the snapshot, the entry
     * count or the output. Asked here, inside the same claim, because nothing
     * else in a save would ever mention it. Reported below with the contested
     * addresses, which go missing the same way. The device space has no
     * counterpart: Part 103 QUERY MISSING SHORT ADDRESS is not implemented.
     */
    DaliError              missing_err = DALI_OK;
    const ShellUnaddressed missing     = shell_unaddressed_probe(&missing_err);

    /* The snapshot is built inside the claim, because recording each control
     * device's instance settings is more bus traffic and needs it too. */
    err = dali_snapshot_from_inventory(&s_backup, inventory);
    ShellInstanceRecordCounts instance_counts;
    memset(&instance_counts, 0, sizeof(instance_counts));
    if (err == DALI_OK) {
        shell_backup_record_instances(inventory, &transport, &instance_counts);
    }

    shell_inventory_replace(inventory);
    shell_bus_release();

    if (err != DALI_OK) {
        s_backup_valid = false;
        dali_cli_print_error(&s_out, "backup save", err);
        return;
    }
    s_backup_valid        = true;
    s_backup_from_storage = false;

    for (uint8_t i = 0u; i < s_backup.entry_count; i++) {
        if (!s_backup.entries[i].has_identification) {
            unanchored++;
        }
    }

    shell_printf("backup: recorded %u entr%s from %u address(es)\r\n",
           (unsigned)s_backup.entry_count,
           s_backup.entry_count == 1u ? "y" : "ies",
           (unsigned)found);
    shell_backup_report_instances("backup", &instance_counts);

    if (unanchored > 0u) {
        shell_printf("backup: %u entr%s %s no identification number and cannot "
                     "be restored\r\n",
               (unsigned)unanchored,
               unanchored == 1u ? "y" : "ies",
               unanchored == 1u ? "has" : "have");
        for (uint8_t i = 0u; i < s_backup.entry_count; i++) {
            if (!s_backup.entries[i].has_identification) {
                shell_backup_print_entry(&s_backup.entries[i]);
            }
        }
    }

    /*
     * Contested addresses, which are the worse case and the quieter one.
     *
     * An unanchored entry is at least an entry: the operator can see the
     * address in `backup status` and knows one fixture needs doing by hand. A
     * contested address produces no entry at all. One answering undecodably is
     * marked occupied but deliberately not `present`, and the snapshot records
     * only what is present; one listed as present whose identity collided is
     * left out by the snapshot itself. Without this the units on it are
     * missing from the backup, from its entry count, and from the output, and
     * the first anyone hears of it is a restore that puts back fewer fixtures
     * than went in.
     */
    const unsigned gear_contested = (unsigned)inventory->undecodable_count +
                                    (unsigned)inventory->identity_collision_count;
    if (gear_contested > 0u || inventory->undecodable_device_count > 0u) {
        shell_printf("backup: %u address(es) are contested and NOT recorded "
                     "here\r\n",
               gear_contested + (unsigned)inventory->undecodable_device_count);
        for (uint8_t addr = 0u; addr < DALI_SHORT_ADDRESS_COUNT; addr++) {
            const DaliDiscoveryDeviceInfo *device =
                dali_discovery_inventory_get(inventory, addr);
            if (device == NULL) {
                continue;
            }
            if (dali_discovery_gear_address_contested(device)) {
                shell_printf("  gear a%u: contested\r\n", (unsigned)addr);
            }
            if (device->has_undecodable_device_activity) {
                shell_printf("  device d%u: contested\r\n", (unsigned)addr);
            }
        }
        shell_printf("backup: units sharing one short address answer as one, so "
                     "no identity can be read through them and nothing here can "
                     "put them back\r\n");
        if (gear_contested > 0u) {
            shell_printf("backup: 'address <aN> clear' frees the gear ones for "
                         "'commission unaddressed'\r\n");
        }
        /* A device address is contested here only when it answered with
         * undecodable activity, which is also what opens the contested arm of
         * `address <dN> clear`. Devices sharing an address that read as
         * silence instead are not caught here at all; they show up as entries
         * missing from the bus. */
        if (inventory->undecodable_device_count > 0u) {
            shell_printf("backup: 'address <dN> clear' frees the device ones for "
                         "'commission devices'\r\n");
        }
    }

    /*
     * Warned, not refused: saving with a unit deliberately left unaddressed is
     * a legitimate thing to do, and the operator is the one who knows whether
     * this is that. What must not happen is a save that drops a fixture and
     * says nothing.
     */
    if (missing == SHELL_UNADDRESSED_SOME &&
        missing_err == DALI_ERR_RX_ACTIVITY) {
        shell_printf("backup: more than one unit on the bus reports no short "
                     "address, and none of them is recorded here\r\n");
        shell_printf("backup: run 'commission unaddressed', then 'backup save' "
                     "again, to include them\r\n");
    } else if (missing == SHELL_UNADDRESSED_SOME) {
        shell_printf("backup: gear on the bus reports no short address and is "
                     "NOT recorded here\r\n");
        shell_printf("backup: run 'commission unaddressed', then 'backup save' "
                     "again, to include it\r\n");
    } else if (missing == SHELL_UNADDRESSED_UNREADABLE) {
        shell_printf("backup: whether any gear has no short address is "
                     "unreadable (%s); a unit with none would be missing "
                     "here\r\n", shell_err(missing_err));
    }

    uint32_t len = 0u;
    if (dali_snapshot_encode(&s_backup,
                             s_backup_blob,
                             (uint32_t)sizeof(s_backup_blob),
                             &len) != DALI_OK) {
        shell_printf("backup: encode failed; held in RAM only\r\n");
        return;
    }

    if (s_session.hooks.snapshot_save == NULL) {
        shell_printf("backup: held in RAM only - this front end has no persistent "
                     "store; keep a copy with 'backup export'\r\n");
    } else if (s_session.hooks.snapshot_save(s_session.hooks.ctx, s_backup_blob, len)) {
        shell_printf("backup: stored (%u bytes)\r\n", (unsigned)len);
    } else {
        shell_printf("backup: could not be stored; held in RAM only - keep a copy "
                     "with 'backup export'\r\n");
    }
}

/* Shared by both plans: what could not be done, and to which unit. */
static void shell_restore_print_conflicts(const char                *verb,
                                          const DaliRestoreConflict *items,
                                          uint8_t                    count,
                                          uint16_t                   total)
{
    if (total == 0u) {
        return;
    }

    shell_printf("%s: %u conflict(s)%s\r\n",
           verb,
           (unsigned)total,
           total > count ? ", first few:" : ":");

    for (uint8_t i = 0u; i < count; i++) {
        const DaliRestoreConflict *conflict = &items[i];
        shell_printf("  %s %s%u: %s",
               dali_restore_space_name(conflict->space),
               conflict->space == DALI_SNAPSHOT_SPACE_GEAR ? "a" : "d",
               (unsigned)conflict->address,
               dali_restore_conflict_name(conflict->kind));
        if (conflict->other_address < DALI_SHORT_ADDRESS_COUNT) {
            shell_printf(" (%u)", (unsigned)conflict->other_address);
        }
        shell_printf("\r\n");
    }

    /*
     * A contested address earns a line of follow-on that the other kinds do
     * not, whether it is reported for itself or as the target a move wanted.
     * Every other conflict names an address an operator can go and look at;
     * this one names an address that holds no unit anything can address
     * alone, and the fix is a sequence rather than a lookup. Read from the
     * stored conflicts rather than the total for the same reason the list
     * above is: one past the cap was never recorded, so nothing here knows its
     * kind.
     */
    bool gear_contested   = false;
    bool device_contested = false;
    for (uint8_t i = 0u; i < count; i++) {
        if (items[i].kind != DALI_RESTORE_CONFLICT_TARGET_CONTESTED &&
            items[i].kind != DALI_RESTORE_CONFLICT_CONTESTED) {
            continue;
        }
        if (items[i].space == DALI_SNAPSHOT_SPACE_GEAR) {
            gear_contested = true;
        } else {
            device_contested = true;
        }
    }
    if (gear_contested) {
        shell_printf("%s: free a contested address with 'address <aN> clear', "
                     "then 'commission unaddressed', then run this again\r\n",
                     verb);
    }
    /* Split by space because the walk that re-addresses them differs. */
    if (device_contested) {
        shell_printf("%s: free a contested d<N> with 'address <dN> clear', then "
                     "'commission devices', then run this again\r\n", verb);
    }
}

static void shell_restore_print_plan(const DaliRestorePlan *plan)
{
    shell_printf("restore: %u matched, %u already correct, %u move(s)\r\n",
           (unsigned)plan->matched_count,
           (unsigned)plan->already_correct_count,
           (unsigned)plan->move_count);

    for (uint8_t i = 0u; i < plan->move_count; i++) {
        const DaliRestoreMove *move = &plan->moves[i];
        const char            *note = "";
        switch (move->kind) {
            case DALI_RESTORE_MOVE_STAGE:
                note = "  (staging, placed by a later step)";
                break;
            case DALI_RESTORE_MOVE_DISPLACE:
                note = "  (not in the backup, moved aside)";
                break;
            case DALI_RESTORE_MOVE_PLACE:
            default:
                break;
        }
        shell_printf("  %u. %s %s%u -> %s%u%s\r\n",
               (unsigned)(i + 1u),
               dali_restore_space_name(move->space),
               move->space == DALI_SNAPSHOT_SPACE_GEAR ? "a" : "d",
               (unsigned)move->from,
               move->space == DALI_SNAPSHOT_SPACE_GEAR ? "a" : "d",
               (unsigned)move->to,
               note);
    }

    shell_restore_print_conflicts("restore",
                                  plan->conflicts,
                                  plan->conflict_count,
                                  plan->conflict_total);

    if (plan->incomplete) {
        shell_printf("restore: plan is incomplete and must not be applied\r\n");
    }
}

/*
 * Hold a backup and a fresh scan of the bus, the two inputs every plan needs.
 * Returns false having printed why not; on true the scan is in
 * s_inventory_scratch and the backup in s_backup.
 */
static bool shell_restore_refresh(const char *verb)
{
    /* The storage load below decodes through s_backup_blob, which an open
     * import is filling. Refuse rather than plan against half a paste. */
    if (shell_backup_import_blocks(verb)) {
        return false;
    }

    shell_backup_load_from_storage();
    if (!s_backup_valid) {
        shell_printf("%s: no backup held; run 'backup save' first\r\n", verb);
        return false;
    }

    DaliDiscoveryInventory *inventory = &s_inventory_scratch;
    DaliDiscoveryTransport  transport = shell_discovery_transport();
    uint8_t                 found     = 0u;

    if (!shell_bus_claim(verb)) {
        shell_printf("%s: bus busy\r\n", verb);
        return false;
    }

    shell_printf("%s: scanning\r\n", verb);
    DaliDiscoveryScanResult scan_result;
    DaliError err = dali_discovery_scan_ex(inventory, &transport, NULL, NULL,
                                           &found, shell_scan_options(),
                                           &scan_result);
    shell_report_scan_quiescence(verb, &scan_result);
    if (err != DALI_OK) {
        shell_inventory_reset();
        shell_bus_release();
        shell_printf("%s: scan ERR %s\r\n", verb, shell_err(err));
        return false;
    }

    shell_fill_missing_identities(inventory, &transport);

    shell_inventory_replace(inventory);
    shell_bus_release();
    return true;
}

/* Build the address plan against a fresh scan. False having printed why not. */
static bool shell_restore_build_plan(const char *verb, DaliRestorePlan *plan)
{
    if (!shell_restore_refresh(verb)) {
        return false;
    }

    DaliError err = dali_restore_plan(plan, &s_backup, &s_inventory_scratch);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, verb, err);
        return false;
    }
    return true;
}

/* The same, for the group plan. */
static bool shell_restore_build_group_plan(const char           *verb,
                                           DaliRestoreGroupPlan *plan)
{
    if (!shell_restore_refresh(verb)) {
        return false;
    }

    DaliError err = dali_restore_plan_groups(plan, &s_backup, &s_inventory_scratch);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, verb, err);
        return false;
    }
    return true;
}

/*
 * One move: DTR0 = destination, read back from the unit at its current address,
 * then SET SHORT ADDRESS DTR0 only when the read-back matches. Every move after
 * the first follows a confirmation that left 0x0B -- a5 encoded -- in every
 * other unit's DTR0, so a unit that missed the load would otherwise land on a5.
 *
 * Nothing is reported to the integration here. A move is reported once it is
 * confirmed, by short_address_moved(); reporting it as sent told the
 * integration an address had changed when, on the 1k bus, it had not.
 */
static DaliError shell_restore_apply_move(const DaliTransport    *transport,
                                          const DaliRestoreMove  *move,
                                          DaliRestoreWriteResult *write)
{
    if (move->to >= DALI_SHORT_ADDRESS_COUNT) {
        memset(write, 0, sizeof(*write));
        return DALI_ERR_INVALID;   /* a restore places units; it never clears */
    }
    return dali_restore_write_short_address(transport, move->space, move->from,
                                            move->to, false, write);
}

/* " g0 g3", or " none", so a mask reads the way `discover` prints one. */
static void shell_restore_print_group_mask(uint16_t mask)
{
    if (mask == 0u) {
        shell_printf(" none");
        return;
    }
    for (uint8_t g = 0u; g < DALI_GROUP_COUNT; g++) {
        if ((mask & (uint16_t)(1u << g)) != 0u) {
            shell_printf(" g%u", (unsigned)g);
        }
    }
}

static void shell_restore_print_group_plan(const DaliRestoreGroupPlan *plan)
{
    shell_printf("restore groups: %u matched, %u already correct, %u change(s)\r\n",
           (unsigned)plan->matched_count,
           (unsigned)plan->already_correct_count,
           (unsigned)plan->change_count);

    /*
     * Both masks in full rather than a count of edits. An operator has to be
     * able to see that the backup is the one they meant before it overwrites
     * membership, and "3 changes" does not let them.
     */
    for (uint8_t i = 0u; i < plan->change_count; i++) {
        const DaliRestoreGroupChange *change = &plan->changes[i];
        shell_printf("  %u. a%u", (unsigned)(i + 1u), (unsigned)change->address);
        if (change->address != change->recorded_address) {
            /* The edits go where the gear answers now, not where the backup
             * found it, and the two differ until the addresses are restored. */
            shell_printf(" (backup a%u)", (unsigned)change->recorded_address);
        }
        shell_printf(" now");
        shell_restore_print_group_mask(change->current);
        shell_printf(" ->");
        shell_restore_print_group_mask(change->recorded);
        shell_printf("\r\n");
    }

    shell_restore_print_conflicts("restore groups",
                                  plan->conflicts,
                                  plan->conflict_count,
                                  plan->conflict_total);
}

/* One ADD TO GROUP or REMOVE FROM GROUP, addressed to a single short address. */
static DaliError shell_restore_apply_group_edit(uint8_t addr,
                                                bool    add,
                                                uint8_t group)
{
    const DaliCommandId    id  = add ? DALI_CMD_ADD_TO_GROUP
                                     : DALI_CMD_REMOVE_FROM_GROUP;
    const DaliCommandInfo *cmd = dali_command_lookup(id);
    if (cmd == NULL) {
        return DALI_ERR_INVALID;
    }

    DaliTarget target = { .type = DALI_ADDR_SHORT, .address = addr };
    DaliFrame  frame;

    DaliError err = dali_control_build_config(target, id, group, &frame);
    if (err == DALI_OK) {
        err = shell_send_no_reply(&frame, cmd->send_twice);
    }
    if (err == DALI_OK) {
        shell_notify_config_applied(target, id, group);
    }
    return err;
}

/*
 * Every edit one gear needs, then one read-back of what it ended up in.
 *
 * Additions go first so a fixture is never momentarily in no group at all: a
 * moment lit in two rooms is odd, a moment dark in neither is a fault call.
 *
 * The read-back is not optional. Group commands are unacknowledged, so a driver
 * that took the edits and one that ignored them are identical from here until
 * something asks. It is one read per gear rather than one per edit because
 * sixteen extra round trips per fixture say nothing the final mask does not.
 */
static DaliError shell_restore_apply_group_change(
    const DaliRestoreGroupChange *change,
    uint16_t                     *mask_out)
{
    DaliError err = DALI_OK;

    for (uint8_t g = 0u; g < DALI_GROUP_COUNT && err == DALI_OK; g++) {
        if ((change->add_mask & (uint16_t)(1u << g)) != 0u) {
            err = shell_restore_apply_group_edit(change->address, true, g);
        }
    }
    for (uint8_t g = 0u; g < DALI_GROUP_COUNT && err == DALI_OK; g++) {
        if ((change->remove_mask & (uint16_t)(1u << g)) != 0u) {
            err = shell_restore_apply_group_edit(change->address, false, g);
        }
    }
    if (err != DALI_OK) {
        return err;
    }

    return shell_address_read_groups(change->address, mask_out);
}

static void cmd_restore_groups(const DaliCliTokens      *t,
                               const DaliCliCommandSpec *usage)
{
    const bool apply = (t->count > 2u) && (strcmp(t->tok[2], "apply") == 0);

    if (t->count > 3u || (t->count == 3u && !apply)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    /*
     * Rewriting group membership takes the same authority as moving a short
     * address. It is arguably the more consequential of the two: a fixture on
     * the wrong address is found by the next scan, while a fixture in the wrong
     * group is a light that answers the wrong switch until somebody notices.
     */
    if (apply &&
        !shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION, "restore groups apply")) {
        return;
    }

    const char *verb = apply ? "restore groups apply" : "restore groups";

    static DaliRestoreGroupPlan plan;
    if (!shell_restore_build_group_plan(verb, &plan)) {
        return;
    }

    shell_restore_print_group_plan(&plan);

    if (!apply) {
        if (dali_restore_group_plan_is_clean(&plan)) {
            shell_printf("restore groups: membership matches the backup; "
                         "nothing to do\r\n");
        } else if (plan.change_count > 0u) {
            shell_printf("restore groups: run 'restore groups apply' to "
                         "execute\r\n");
        }
        return;
    }

    if (plan.change_count == 0u) {
        shell_printf("restore groups: nothing to apply\r\n");
        return;
    }

    if (!shell_bus_claim("restore groups apply")) {
        shell_printf("restore groups apply: bus busy\r\n");
        return;
    }

    uint8_t applied  = 0u;
    uint8_t mismatch = 0u;

    for (uint8_t i = 0u; i < plan.change_count; i++) {
        const DaliRestoreGroupChange *change = &plan.changes[i];
        uint16_t                      mask   = 0u;

        DaliError err = shell_restore_apply_group_change(change, &mask);

        shell_printf("  %u/%u a%u:",
               (unsigned)(i + 1u),
               (unsigned)plan.change_count,
               (unsigned)change->address);

        if (err != DALI_OK) {
            shell_printf(" %s\r\n", shell_err(err));
            /*
             * One gear's membership does not depend on another's, so unlike a
             * move there is no plan left to invalidate and nothing here is half
             * done in a way the next run cannot see. Stop anyway: an error at
             * this layer is the bus failing rather than a driver disagreeing,
             * and the rest of the run would fail the same way.
             */
            shell_printf("restore groups apply: stopped after %u of %u; re-run "
                         "'restore groups' to see what remains\r\n",
                   (unsigned)applied,
                   (unsigned)plan.change_count);
            break;
        }

        applied++;
        shell_restore_print_group_mask(mask);
        if (mask == change->recorded) {
            shell_printf("  OK\r\n");
        } else {
            mismatch++;
            shell_printf("  MISMATCH, wanted");
            shell_restore_print_group_mask(change->recorded);
            shell_printf("\r\n");
        }
    }

    shell_bus_release();

    if (applied == plan.change_count) {
        shell_printf("restore groups apply: %u gear updated\r\n",
                     (unsigned)applied);
    }
    if (mismatch > 0u) {
        /* Reported separately from an error because the traffic went out
         * cleanly and the gear simply did not end up where it was told. */
        shell_printf("restore groups apply: %u gear did not report the recorded "
                     "membership afterwards\r\n", (unsigned)mismatch);
    }
    shell_printf("restore groups apply: verify with 'restore groups' or "
                 "'discover'\r\n");
}

/* " scheme instance -> device-instance, enabled no -> yes" for a mask. */
static void shell_restore_print_instance_changes(uint8_t                     mask,
                                                 const DaliInstanceSettings *from,
                                                 const DaliInstanceSettings *to)
{
    bool first = true;
    for (uint8_t bit = 0x01u; bit <= DALI_RESTORE_INSTANCE_GROUPS; bit <<= 1u) {
        if ((mask & bit) == 0u) {
            continue;
        }
        shell_printf("%s %s ", first ? "" : ",", dali_restore_instance_field_name(bit));
        shell_print_instance_field(bit, from);
        shell_printf(" -> ");
        shell_print_instance_field(bit, to);
        first = false;
    }
}

typedef struct {
    uint8_t located;     /* recorded instances whose device was found */
    uint8_t correct;     /* already holding what was recorded */
    uint8_t changes;     /* needing at least one write */
    uint8_t skipped;     /* not answering, or now a different type */
    uint8_t unlocated;   /* their device could not be found */
    uint8_t applied;     /* written and read back as recorded */
    uint8_t mismatch;    /* written, but read back otherwise or not at all */
} ShellInstanceRestoreCounts;

/*
 * One recorded instance: read it where its device answers now, report what
 * differs, and with `apply` write that and read it back. False when the bus
 * failed and the run should stop.
 */
static bool shell_restore_one_instance(const char                 *verb,
                                       const DaliDiscoveryTransport *transport,
                                       uint8_t                     addr,
                                       const DaliSnapshotInstance *rec,
                                       bool                        apply,
                                       ShellInstanceRestoreCounts *counts)
{
    const DaliSnapshotEntry *entry = &s_backup.entries[rec->entry_index];
    DaliInstanceSettings     current;
    DaliError err = dali_restore_read_instance_settings(transport, addr,
                                                        rec->instance, &current);
    if (err == DALI_ERR_TIMEOUT) {
        counts->skipped++;
        shell_printf("  d%u.%u: does not answer; skipped\r\n",
                     (unsigned)addr, (unsigned)rec->instance);
        return true;
    }
    if (err != DALI_OK) {
        shell_printf("  d%u.%u: %s\r\n", (unsigned)addr, (unsigned)rec->instance,
                     shell_err(err));
        shell_printf("%s: stopped; re-run 'restore instances' to see what "
                     "remains\r\n", verb);
        return false;
    }
    if (rec->settings.has_type && current.has_type &&
        rec->settings.type != current.type) {
        /* A different kind of instance now: its settings would mean something
         * else, so nothing is written to it. */
        counts->skipped++;
        shell_printf("  d%u.%u: now type %u, recorded as type %u; skipped\r\n",
                     (unsigned)addr, (unsigned)rec->instance,
                     (unsigned)current.type, (unsigned)rec->settings.type);
        return true;
    }

    const uint8_t mask = dali_restore_instance_write_mask(&rec->settings, &current);
    if (mask == 0u) {
        counts->correct++;
        return true;
    }
    counts->changes++;

    shell_printf("  d%u.%u", (unsigned)addr, (unsigned)rec->instance);
    if (addr != entry->short_address) {
        /* Written where the device answers now, which differs from where the
         * backup found it until the addresses are restored. */
        shell_printf(" (backup d%u)", (unsigned)entry->short_address);
    }
    shell_printf(":");
    shell_restore_print_instance_changes(mask, &current, &rec->settings);
    if (!apply) {
        shell_printf("\r\n");
        return true;
    }

    err = dali_restore_write_instance_settings(transport, addr, rec->instance,
                                               &rec->settings, mask);
    if (err != DALI_OK) {
        shell_printf("  %s\r\n", shell_err(err));
        shell_printf("%s: stopped; re-run 'restore instances' to see what "
                     "remains\r\n", verb);
        return false;
    }

    /* Each write is unacknowledged, so only a read says it landed. */
    DaliInstanceSettings after;
    err = dali_restore_read_instance_settings(transport, addr, rec->instance, &after);
    const uint8_t remaining = (err == DALI_OK)
        ? dali_restore_instance_write_mask(&rec->settings, &after) : mask;
    if (err == DALI_OK && remaining == 0u) {
        counts->applied++;
        shell_printf("  OK\r\n");
    } else {
        counts->mismatch++;
        shell_printf("  NOT CONFIRMED:");
        for (uint8_t bit = 0x01u; bit <= DALI_RESTORE_INSTANCE_GROUPS; bit <<= 1u) {
            if ((remaining & bit) != 0u) {
                shell_printf(" %s", dali_restore_instance_field_name(bit));
            }
        }
        shell_printf("\r\n");
    }
    return true;
}

/*
 * `restore instances [apply]`: put each recorded control-device instance's
 * generic settings back. Planned against a fresh scan, so each device is found
 * by identification number wherever it answers now; read, compared and, with
 * `apply`, written and read back one instance at a time.
 */
static void cmd_restore_instances(const DaliCliTokens      *t,
                                  const DaliCliCommandSpec *usage)
{
    const bool apply = (t->count > 2u) && (strcmp(t->tok[2], "apply") == 0);

    if (t->count > 3u || (t->count == 3u && !apply)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }
    /* The same authority as the group restore: it rewrites configuration on
     * every recorded device, and an event scheme or group set wrongly is an
     * occupancy or a switch that stops reaching its lights. */
    if (apply &&
        !shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION, "restore instances apply")) {
        return;
    }

    const char *verb = apply ? "restore instances apply" : "restore instances";
    if (!shell_restore_refresh(verb)) {
        return;
    }
    if (s_backup.instance_count == 0u) {
        shell_printf("%s: the backup records no instance settings\r\n", verb);
        return;
    }
    if (!shell_bus_claim(verb)) {
        shell_printf("%s: bus busy\r\n", verb);
        return;
    }

    const DaliDiscoveryTransport transport = shell_discovery_transport();
    ShellInstanceRestoreCounts   counts;
    memset(&counts, 0, sizeof(counts));
    bool running = true;

    for (uint8_t e = 0u; e < s_backup.entry_count && running; e++) {
        bool    has_instances = false;
        uint8_t recorded      = 0u;
        for (uint8_t i = 0u; i < s_backup.instance_count; i++) {
            if (s_backup.instances[i].entry_index == e) {
                has_instances = true;
                recorded++;
            }
        }
        if (!has_instances) {
            continue;
        }

        uint8_t                 addr     = 0u;
        DaliRestoreConflictKind conflict = DALI_RESTORE_CONFLICT_MISSING;
        if (!dali_restore_locate_device(&s_backup, e, &s_inventory_scratch, &addr,
                                        &conflict)) {
            counts.unlocated = (uint8_t)(counts.unlocated + recorded);
            shell_printf("  backup d%u: %s; its %u instance(s) are not restored\r\n",
                         (unsigned)s_backup.entries[e].short_address,
                         dali_restore_conflict_name(conflict), (unsigned)recorded);
            continue;
        }

        for (uint8_t i = 0u; i < s_backup.instance_count && running; i++) {
            const DaliSnapshotInstance *rec = &s_backup.instances[i];
            if (rec->entry_index != e) {
                continue;
            }
            counts.located++;
            running = shell_restore_one_instance(verb, &transport, addr, rec, apply,
                                                 &counts);
        }
    }

    shell_bus_release();

    shell_printf("%s: %u located, %u already correct, %u to change, %u skipped, "
                 "%u not located\r\n",
                 verb, (unsigned)counts.located, (unsigned)counts.correct,
                 (unsigned)counts.changes, (unsigned)counts.skipped,
                 (unsigned)counts.unlocated);
    if (!apply) {
        if (counts.changes > 0u) {
            shell_printf("restore instances: run 'restore instances apply' to "
                         "execute\r\n");
        } else if (counts.skipped == 0u && counts.unlocated == 0u) {
            shell_printf("restore instances: every recorded instance matches the "
                         "backup; nothing to do\r\n");
        }
        return;
    }
    shell_printf("%s: %u confirmed", verb, (unsigned)counts.applied);
    if (counts.mismatch > 0u) {
        shell_printf(", %u not confirmed by the read-back", (unsigned)counts.mismatch);
    }
    shell_printf("\r\n");
}

static void cmd_restore(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_RESTORE);

    /*
     * Group membership is a separate repair with its own plan. It does not
     * depend on the addresses having been restored, and `restore apply` must
     * never reach it: an operator putting addresses back has not thereby asked
     * for every fixture's group membership to be rewritten from the backup.
     */
    if (strcmp(t->tok[1], "groups") == 0) {
        cmd_restore_groups(t, usage);
        return;
    }
    /* Instance settings likewise: a repair of its own, never part of apply. */
    if (strcmp(t->tok[1], "instances") == 0) {
        cmd_restore_instances(t, usage);
        return;
    }

    const bool apply = (strcmp(t->tok[1], "apply") == 0);

    if (t->count != 2u || (!apply && strcmp(t->tok[1], "plan") != 0)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    /*
     * `plan` is read-only and needs no policy. `apply` moves short addresses,
     * which is the same authority `commission` needs and is refused on a
     * surface that has not opted in.
     */
    if (apply && !shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION, "restore apply")) {
        return;
    }

    static DaliRestorePlan plan;
    if (!shell_restore_build_plan(apply ? "restore apply" : "restore plan", &plan)) {
        return;
    }

    shell_restore_print_plan(&plan);

    if (!apply) {
        if (dali_restore_plan_is_clean(&plan)) {
            shell_printf("restore: bus matches the backup; nothing to do\r\n");
        } else if (plan.move_count > 0u && !plan.incomplete) {
            shell_printf("restore: run 'restore apply' to execute\r\n");
        }
        return;
    }

    if (plan.incomplete) {
        return;
    }
    if (plan.move_count == 0u) {
        shell_printf("restore: nothing to apply\r\n");
        return;
    }

    if (!shell_bus_claim("restore apply")) {
        shell_printf("restore apply: bus busy\r\n");
        return;
    }

    DaliDiscoveryTransport transport = shell_discovery_transport();
    uint8_t applied = 0u;
    for (uint8_t i = 0u; i < plan.move_count; i++) {
        const DaliRestoreMove *move = &plan.moves[i];
        const char *prefix = move->space == DALI_SNAPSHOT_SPACE_GEAR ? "a" : "d";

        /*
         * Sent is not moved. SET SHORT ADDRESS is unacknowledged and nothing
         * here detects a collision, so each move is confirmed on the bus --
         * the unit answers at `to`, `from` is silent, and the identification
         * number at `to` is the unit's -- before the next move is allowed to
         * rely on it.
         */
        DaliRestoreWriteResult write;
        DaliRestoreMoveCheck check = DALI_RESTORE_MOVE_CONFIRMED;
        DaliError probe_err = DALI_OK;
        char note[SHELL_WRITE_NOTE_MAX];

        DaliError err = shell_restore_apply_move(&transport, move, &write);
        const bool sent = (err == DALI_OK) &&
                          dali_restore_write_was_sent(write.outcome);
        if (sent) {
            err = dali_restore_confirm_move(&transport, move, &check, &probe_err);
        }

        if (err != DALI_OK) {
            shell_printf("  %u/%u %s%u -> %s%u: %s%s\r\n",
                         (unsigned)(i + 1u), (unsigned)plan.move_count,
                         prefix, (unsigned)move->from,
                         prefix, (unsigned)move->to, shell_err(err),
                         write.pair_attempted
                             ? " while SET SHORT ADDRESS went out; the unit may "
                               "have moved"
                             : " before SET SHORT ADDRESS; nothing moved");
        } else if (!sent) {
            shell_printf("  %u/%u %s%u -> %s%u: %s; nothing further sent\r\n",
                         (unsigned)(i + 1u), (unsigned)plan.move_count,
                         prefix, (unsigned)move->from,
                         prefix, (unsigned)move->to,
                         shell_write_refusal(note, sizeof(note), prefix,
                                             move->from, &write));
        } else if (check != DALI_RESTORE_MOVE_CONFIRMED) {
            shell_printf("  %u/%u %s%u -> %s%u: sent, not confirmed: %s%s%s\r\n",
                         (unsigned)(i + 1u), (unsigned)plan.move_count,
                         prefix, (unsigned)move->from,
                         prefix, (unsigned)move->to,
                         dali_restore_move_check_name(check),
                         check == DALI_RESTORE_MOVE_UNREADABLE ? ", " : "",
                         check == DALI_RESTORE_MOVE_UNREADABLE
                             ? shell_err(probe_err) : "");
        } else {
            shell_printf("  %u/%u %s%u -> %s%u: OK\r\n",
                         (unsigned)(i + 1u), (unsigned)plan.move_count,
                         prefix, (unsigned)move->from,
                         prefix, (unsigned)move->to);
        }
        if (sent && write.loads > 1u) {
            shell_printf("    %s\r\n",
                         shell_write_reload_note(note, sizeof(note), prefix,
                                                 move->from, &write));
        }

        if (err != DALI_OK || !sent || check != DALI_RESTORE_MOVE_CONFIRMED) {
            /*
             * Stop at the first move that did not provably land. The plan's
             * later moves assume it did, so continuing would send a unit onto
             * an address the plan believes was vacated and the bus has not
             * shown to be. Re-running `restore plan` against the bus as it now
             * stands is the recovery, and it is safe because nothing here
             * opened an addressing window.
             */
            shell_printf("restore apply: stopped after %u of %u move(s); "
                         "re-run 'restore plan' to see what remains\r\n",
                   (unsigned)applied,
                   (unsigned)plan.move_count);
            break;
        }
        applied++;

        /*
         * The same report `address set` makes, on a stricter confirmation: both
         * ends and the identification number at `to`. One move at a time, in
         * plan order, is what keeps the integration's caches in step with the
         * bus — the plan only moves a unit onto an address the bus has already
         * shown vacated, so each report lands on a slot the previous one freed.
         * Device moves report nothing; see the hooks in dali_shell.h.
         */
        if (move->space == DALI_SNAPSHOT_SPACE_GEAR &&
            s_session.hooks.short_address_moved != NULL) {
            s_session.hooks.short_address_moved(s_session.hooks.ctx,
                                                move->from, move->to);
        }
    }

    shell_bus_release();

    if (applied == plan.move_count) {
        shell_printf("restore apply: %u move(s) applied, each confirmed on the "
                     "bus\r\n", (unsigned)applied);
        shell_printf("restore apply: 'restore plan' shows anything the plan "
                     "could not reach\r\n");
    }

    /*
     * Nothing is published as a whole here. The only inventory this session
     * holds is the scan the plan was built from, which is the bus as it stood
     * before the first move: handing that to the integration filed every moved
     * gear's groups under the address it had just left, and persisted them
     * there. Each confirmed gear move was reported above as it landed, and a
     * move that could not be confirmed reports nothing, as it does for
     * `address`.
     */
}

static void cmd_dtrcheck(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_DTRCHECK);
    uint8_t addr;
    uint8_t reg;
    uint8_t value;

    if (!dali_cli_parse_short_addr(t->tok[1], &addr) ||
        !dali_cli_parse_u8(t->tok[2], 2u, &reg) ||
        !dali_cli_parse_u8(t->tok[3], 255u, &value)) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    DaliSequence seq;
    DaliError err = dali_input_build_dtr_check_sequence(addr, (DaliDtrRegister)reg,
                                                        value, &seq);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, "dtrcheck", err);
        return;
    }

    DaliSequenceResult result;
    err = shell_sched_sequence_sync(&seq, &result);
    if (err != DALI_OK) {
        shell_print_sequence_result("dtrcheck", err, &result);
        return;
    }

    DaliFrame reply;
    if (!dali_sequence_result_last_reply(&result, &reply)) {
        shell_printf("dtrcheck: DTR%u no reply\r\n", (unsigned)reg);
        return;
    }

    uint8_t read_back = (uint8_t)(reply.data & 0xFFu);
    shell_printf("dtrcheck: DTR%u wrote %u (0x%02X), read %u (0x%02X) - %s\r\n",
           (unsigned)reg, (unsigned)value, (unsigned)value,
           (unsigned)read_back, (unsigned)read_back,
           read_back == value ? "match" : "MISMATCH");
}

/* ---------------------------------------------------------------------------
 * Device types 6 and 8
 *
 * Every command here goes out as one sequence: the DTR loads, ENABLE DEVICE
 * TYPE, and the command itself cannot be separated without the gear answering
 * a different question than the one asked.
 * --------------------------------------------------------------------------*/

static bool shell_parse_dt_dtr_bytes(const DaliCliTokens *t,
                                    uint8_t              first_token,
                                    uint8_t              dtr_count,
                                    uint8_t             *dtr)
{
    for (uint8_t i = 0u; i < dtr_count; i++) {
        if (!dali_cli_parse_u8(t->tok[first_token + i], 255u, &dtr[i])) {
            return false;
        }
    }
    return true;
}

static void shell_run_dt_command(const char             *verb,
                                uint8_t                 device_type,
                                const DaliCliDtCommand *spec,
                                uint8_t                 addr,
                                const uint8_t          *dtr)
{
    DaliFrame command = spec->build(addr);
    if (command.bit_length == 0u) {
        dali_cli_print_error(&s_out, spec->name, DALI_ERR_INVALID);
        return;
    }

    bool send_twice = spec->kind == DALI_CLI_DT_CONFIG;
    bool expects_reply = spec->kind == DALI_CLI_DT_QUERY;

    DaliSequence seq;
    DaliError err = device_type == 6u
        ? dali_dt6_build_command_sequence(command, send_twice, expects_reply,
                                          dtr, spec->dtr_count, &seq)
        : dali_dt8_build_command_sequence(command, send_twice, expects_reply,
                                          dtr, spec->dtr_count, &seq);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, spec->name, err);
        return;
    }

    DaliSequenceResult result;
    err = shell_sched_sequence_sync(&seq, &result);
    if (err != DALI_OK) {
        shell_print_sequence_result(spec->name, err, &result);
        return;
    }

    if (!expects_reply) {
        shell_printf("%s %s: OK\r\n", verb, spec->name);
        return;
    }

    DaliFrame reply;
    uint8_t step = (uint8_t)(spec->dtr_count + 1u);
    if (!dali_sequence_result_reply(&result, step, &reply)) {
        shell_printf("%s: no reply captured\r\n", spec->name);
        return;
    }
    dali_cli_print_response(&s_out, spec->name, spec->response_kind, &reply);
}

static void cmd_dt6(const DaliCliTokens *t)
{
    uint8_t addr;
    if (!dali_cli_parse_short_addr(t->tok[1], &addr)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_DT6));
        return;
    }

    const DaliCliDtCommand *spec = dali_cli_dt6_find(t->tok[2]);
    if (spec == NULL) {
        shell_printf("dt6: unknown command '%s'\r\n", t->tok[2]);
        shell_printf("use 'list dt6'\r\n");
        return;
    }

    uint8_t dtr[DALI_DT6_MAX_DTR_BYTES] = {0};
    if (t->count != (uint8_t)(3u + spec->dtr_count) ||
        !shell_parse_dt_dtr_bytes(t, 3u, spec->dtr_count, dtr)) {
        shell_printf("usage: dt6 <addr> %s", spec->name);
        for (uint8_t i = 0u; i < spec->dtr_count; i++) {
            shell_printf(" <0-255>");
        }
        shell_printf("\r\n");
        if (spec->dtr_help != NULL) {
            shell_printf("       %s\r\n", spec->dtr_help);
        }
        return;
    }

    shell_run_dt_command("dt6", 6u, spec, addr, dtr);
}

static void cmd_dt8(const DaliCliTokens *t)
{
    uint8_t addr;
    if (!dali_cli_parse_short_addr(t->tok[1], &addr)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_DT8));
        return;
    }

    const DaliCliDtCommand *spec = dali_cli_dt8_find(t->tok[2]);
    if (spec == NULL) {
        shell_printf("dt8: unknown command '%s'\r\n", t->tok[2]);
        shell_printf("use 'list dt8'\r\n");
        return;
    }

    if (spec->kind == DALI_CLI_DT_COLOUR16) {
        const DaliCliDt8Selector *sel = t->count == 4u
                                      ? dali_cli_dt8_selector_find(t->tok[3])
                                      : NULL;
        if (sel == NULL) {
            shell_printf("usage: dt8 <addr> colour <selector>\r\n");
            shell_printf("       use 'list selectors'\r\n");
            return;
        }

        DaliSequence seq;
        DaliError err = dali_dt8_build_colour_value_sequence(addr, sel->selector, &seq);
        if (err != DALI_OK) {
            dali_cli_print_error(&s_out, "colour", err);
            return;
        }

        DaliSequenceResult result;
        err = shell_sched_sequence_sync(&seq, &result);
        if (err != DALI_OK) {
            shell_print_sequence_result("colour", err, &result);
            return;
        }

        uint16_t value = 0u;
        err = dali_dt8_colour_value_from_sequence(&result, &value);
        if (err != DALI_OK) {
            dali_cli_print_error(&s_out, "colour", err);
            return;
        }

        shell_printf("colour %s: %u (0x%04X)", sel->name, (unsigned)value, (unsigned)value);
        if (sel->selector == DALI_DT8_VALUE_COLOUR_TEMP_TC) {
            shell_printf(" = %u K", (unsigned)dali_dt8_mirek_to_kelvin(value));
        }
        shell_printf("\r\n");
        return;
    }

    uint8_t dtr[DALI_DT8_MAX_DTR_BYTES] = {0};
    if (t->count != (uint8_t)(3u + spec->dtr_count) ||
        !shell_parse_dt_dtr_bytes(t, 3u, spec->dtr_count, dtr)) {
        shell_printf("usage: dt8 <addr> %s", spec->name);
        for (uint8_t i = 0u; i < spec->dtr_count; i++) {
            shell_printf(" <0-255>");
        }
        shell_printf("\r\n");
        if (spec->dtr_help != NULL) {
            shell_printf("       %s\r\n", spec->dtr_help);
        }
        return;
    }

    shell_run_dt_command("dt8", 8u, spec, addr, dtr);
}

/* ---------------------------------------------------------------------------
 * Part 103 instance query and configuration
 * --------------------------------------------------------------------------*/

static void cmd_iquery(const DaliCliTokens *t)
{
    uint8_t addr;
    uint8_t instance;

    if (!dali_cli_parse_short_addr(t->tok[1], &addr) ||
        !dali_cli_parse_instance_selector(t->tok[2], &instance)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_IQUERY));
        return;
    }

    const DaliCliInstanceQuery *spec = dali_cli_iquery_find(t->tok[3]);
    if (spec == NULL) {
        shell_printf("iquery: unknown query '%s'\r\n", t->tok[3]);
        shell_printf("use 'list iquery'\r\n");
        return;
    }

    uint8_t dtr0 = 0u;
    uint8_t expected = spec->needs_dtr0 ? 5u : 4u;
    if (t->count != expected ||
        (spec->needs_dtr0 && !dali_cli_parse_u8(t->tok[4], 255u, &dtr0))) {
        shell_printf("usage: iquery <addr> <instance> %s%s\r\n",
               spec->name,
               spec->needs_dtr0 ? " <0-255>" : "");
        if (spec->dtr0_help != NULL) {
            shell_printf("       %s\r\n", spec->dtr0_help);
        }
        return;
    }

    DaliFrame command = spec->build(addr, instance);
    if (command.bit_length == 0u) {
        dali_cli_print_error(&s_out, spec->name, DALI_ERR_INVALID);
        return;
    }
    if (dali_cli_instance_selector_is_multi(instance)) {
        shell_printf("note: %s can reach more than one instance; if several "
                     "answer, the replies collide\r\n", t->tok[2]);
    }

    DaliFrame reply = {0u, 0u};
    DaliError err;

    if (spec->needs_dtr0) {
        /* The selector and the query that reads it must stay together. */
        DaliSequence seq;
        err = dali_input_build_config_sequence(command, false, true, &dtr0, 1u, &seq);
        if (err != DALI_OK) {
            dali_cli_print_error(&s_out, spec->name, err);
            return;
        }

        DaliSequenceResult result;
        err = shell_sched_sequence_sync(&seq, &result);
        if (err != DALI_OK) {
            shell_print_sequence_result(spec->name, err, &result);
            return;
        }
        if (!dali_sequence_result_reply(&result, 1u, &reply)) {
            shell_printf("%s: no reply captured\r\n", spec->name);
            return;
        }
    } else {
        /* Plain instance reads change nothing on the device, so one retry after
         * a lost reply is safe. */
        err = shell_sched_sync(&command, true, 1u, false, &reply);
        if (err != DALI_OK) {
            dali_cli_print_error(&s_out, spec->name, err);
            return;
        }
    }

    dali_cli_print_response(&s_out, spec->name, spec->response_kind, &reply);
}

static void cmd_iconfig(const DaliCliTokens *t)
{
    uint8_t addr;
    uint8_t instance;

    if (!dali_cli_parse_short_addr(t->tok[1], &addr) ||
        !dali_cli_parse_instance_selector(t->tok[2], &instance)) {
        dali_cli_print_usage(&s_out, dali_cli_command_for_id(DALI_CLI_CMD_ICONFIG));
        return;
    }

    const DaliCliInstanceConfig *spec = dali_cli_iconfig_find(t->tok[3]);
    if (spec == NULL) {
        shell_printf("iconfig: unknown command '%s'\r\n", t->tok[3]);
        shell_printf("use 'list iconfig'\r\n");
        return;
    }

    uint8_t dtr[DALI_INPUT_CONFIG_MAX_DTR_BYTES] = {0};
    if (t->count != (uint8_t)(4u + spec->dtr_count) ||
        !shell_parse_dt_dtr_bytes(t, 4u, spec->dtr_count, dtr)) {
        shell_printf("usage: iconfig <addr> <instance> %s", spec->name);
        for (uint8_t i = 0u; i < spec->dtr_count; i++) {
            shell_printf(" <0-255>");
        }
        shell_printf("\r\n");
        if (spec->dtr_help != NULL) {
            shell_printf("       %s\r\n", spec->dtr_help);
        }
        return;
    }

    /* Out-of-range configuration bytes are refused here rather than sent: some
     * gear stores them, and the mistake then shows up as odd behaviour later
     * instead of as a rejected command. */
    for (uint8_t i = 0u; i < spec->dtr_count; i++) {
        if (!dali_cli_dtr_value_valid(&spec->dtr_range[i], dtr[i])) {
            shell_printf("iconfig: DTR%u value %u out of range\r\n",
                   (unsigned)i, (unsigned)dtr[i]);
            if (spec->dtr_help != NULL) {
                shell_printf("       %s\r\n", spec->dtr_help);
            }
            return;
        }
    }

    DaliFrame command = spec->build(addr, instance);
    if (command.bit_length == 0u) {
        dali_cli_print_error(&s_out, spec->name, DALI_ERR_INVALID);
        return;
    }

    DaliSequence seq;
    DaliError err = dali_input_build_config_sequence(command, spec->send_twice, false,
                                                     dtr, spec->dtr_count, &seq);
    if (err != DALI_OK) {
        dali_cli_print_error(&s_out, spec->name, err);
        return;
    }

    DaliSequenceResult result;
    err = shell_sched_sequence_sync(&seq, &result);
    shell_print_sequence_result(spec->name, err, &result);
    if (err == DALI_OK) {
        /* Transmitted, not acknowledged: read the value back with iquery before
         * treating an input-device configuration write as applied. */
        shell_printf("%s: transmitted; verify with iquery\r\n", spec->name);
        if (s_session.hooks.instance_config_applied != NULL) {
            s_session.hooks.instance_config_applied(s_session.hooks.ctx, addr,
                                                    instance);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Vendor helpers
 * --------------------------------------------------------------------------*/

static void cmd_vendor(const DaliCliTokens *t)
{
    const DaliCliCommandSpec *usage = dali_cli_command_for_id(DALI_CLI_CMD_VENDOR);

    if (!dali_cli_has_subcommand(usage, t->tok[1])) {
        dali_cli_print_usage(&s_out, usage);
        return;
    }

    if (strcmp(t->tok[1], "lunatone") == 0) {
        uint8_t addr;
        uint8_t instance;
        if (t->count != 5u ||
            !dali_cli_parse_short_addr(t->tok[2], &addr) ||
            !dali_cli_parse_instance(t->tok[3], &instance)) {
            shell_printf("usage: vendor lunatone <addr> <instance> <name>\r\n");
            return;
        }

        const DaliCliLunatoneCommand *spec = dali_cli_lunatone_find(t->tok[4]);
        if (spec == NULL) {
            shell_printf("vendor: unknown lunatone query '%s'\r\n", t->tok[4]);
            shell_printf("use 'list vendor'\r\n");
            return;
        }

        DaliFrame frame;
        DaliFrame reply = {0u, 0u};
        DaliError err = dali_lunatone_build_instance_command(addr, instance,
                                                             spec->id, &frame);
        if (err == DALI_OK) {
            err = shell_sched_sync(&frame, true, 1u, false, &reply);
        }
        if (err != DALI_OK) {
            dali_cli_print_error(&s_out, spec->name, err);
            return;
        }

        const DaliLunatoneCommandInfo *info = dali_lunatone_command_lookup(spec->id);
        dali_cli_print_response(&s_out, spec->name,
                                info != NULL ? info->response_kind : DALI_RESP_UINT8,
                                &reply);
        return;
    }

    if (strcmp(t->tok[1], "steinel") == 0) {
        uint8_t instance;
        uint32_t raw;
        if (t->count != 4u ||
            !dali_cli_parse_instance(t->tok[2], &instance) ||
            !dali_cli_parse_u32(t->tok[3], 0xFFFFu, &raw)) {
            shell_printf("usage: vendor steinel <instance> <raw>\r\n");
            return;
        }

        const DaliSteinelInstanceInfo *info =
            dali_steinel_hf360_instance_lookup(instance);
        if (info == NULL) {
            shell_printf("vendor steinel: instance %u is not in the HF 360 II profile\r\n",
                   (unsigned)instance);
            return;
        }

        shell_printf("steinel %s (instance %u, type %u): raw=%u\r\n",
               info->name, (unsigned)instance, (unsigned)info->type, (unsigned)raw);
        switch (instance) {
            case DALI_STEINEL_HF360_INSTANCE_TEMPERATURE: {
                int32_t deci = dali_steinel_temperature_deci_c((uint16_t)raw);
                shell_printf("  temperature: %ld.%ld C\r\n",
                       (long)(deci / 10), (long)(deci < 0 ? -(deci % 10) : deci % 10));
                break;
            }
            case DALI_STEINEL_HF360_INSTANCE_HUMIDITY: {
                uint32_t deci = dali_steinel_humidity_deci_percent((uint16_t)raw);
                shell_printf("  humidity: %lu.%lu %%\r\n",
                       (unsigned long)(deci / 10u), (unsigned long)(deci % 10u));
                break;
            }
            case DALI_STEINEL_HF360_INSTANCE_BRIGHTNESS:
                shell_printf("  illuminance: %lu.%02lu lx (scale 0.01)\r\n",
                       (unsigned long)(raw / 100u), (unsigned long)(raw % 100u));
                break;
            default:
                shell_printf("  no conversion defined; the raw value is authoritative\r\n");
                break;
        }
        return;
    }

    dali_cli_print_usage(&s_out, usage);
}

static void cmd_help(void)
{
    dali_cli_print_help(&s_out);
}

/* ---------------------------------------------------------------------------
 * Dispatch
 *
 * The switch has no default case, so a verb added to the CLI table without a
 * handler here is a -Wswitch diagnostic rather than a silently dead command.
 * test_cli additionally asserts that the table and DaliCliCommandId agree.
 * --------------------------------------------------------------------------*/

static void shell_execute(DaliCliCommandId id, const DaliCliTokens *t)
{
    switch (id) {
        case DALI_CLI_CMD_HELP:         cmd_help(); break;
        case DALI_CLI_CMD_STATS:        cmd_stats(); break;
        case DALI_CLI_CMD_QUEUE:        cmd_queue(t); break;
        case DALI_CLI_CMD_BUS:          cmd_bus(t); break;
        case DALI_CLI_CMD_CAPTURE:      cmd_capture(t); break;
        case DALI_CLI_CMD_TRACE:        cmd_trace(t); break;
        case DALI_CLI_CMD_READ:         cmd_read(); break;
        case DALI_CLI_CMD_RXDEBUG:      cmd_rxdebug(); break;
        case DALI_CLI_CMD_RESET:        cmd_reset(); break;

        case DALI_CLI_CMD_LIST:         cmd_list(t); break;
        case DALI_CLI_CMD_SCHEMA:       cmd_schema(); break;
        case DALI_CLI_CMD_QUERY_LIST:   dali_cli_print_table(&s_out, DALI_CLI_TABLE_QUERY); break;
        case DALI_CLI_CMD_SPECIAL_LIST: dali_cli_print_table(&s_out, DALI_CLI_TABLE_SPECIAL); break;
        case DALI_CLI_CMD_CONFIG_LIST:  dali_cli_print_table(&s_out, DALI_CLI_TABLE_CONFIG); break;

        case DALI_CLI_CMD_RAW:          cmd_raw(t, false); break;
        case DALI_CLI_CMD_RAW2:         cmd_raw(t, true); break;
        case DALI_CLI_CMD_DTR:          cmd_dtr(t); break;

        case DALI_CLI_CMD_LEVEL:        cmd_level(t); break;
        case DALI_CLI_CMD_MASK:         cmd_mask(t); break;
        case DALI_CLI_CMD_OFF:
            cmd_target_frame(t, id, dali_control_build_off); break;
        case DALI_CLI_CMD_UP:
            cmd_target_frame(t, id, dali_control_build_up); break;
        case DALI_CLI_CMD_DOWN:
            cmd_target_frame(t, id, dali_control_build_down); break;
        case DALI_CLI_CMD_STEP_UP:
            cmd_target_frame(t, id, dali_control_build_step_up); break;
        case DALI_CLI_CMD_STEP_DOWN:
            cmd_target_frame(t, id, dali_control_build_step_down); break;
        case DALI_CLI_CMD_STEP_OFF:
            cmd_target_frame(t, id, dali_control_build_step_down_and_off); break;
        case DALI_CLI_CMD_ON_STEP:
            cmd_target_frame(t, id, dali_control_build_on_and_step_up); break;
        case DALI_CLI_CMD_CONT_UP:
            cmd_target_frame(t, id, dali_control_build_continuous_up); break;
        case DALI_CLI_CMD_CONT_DOWN:
            cmd_target_frame(t, id, dali_control_build_continuous_down); break;
        case DALI_CLI_CMD_DAPC_SEQ:
            cmd_target_frame(t, id, dali_control_build_enable_dapc_sequence); break;
        case DALI_CLI_CMD_LAST:
            cmd_target_frame(t, id, dali_control_build_go_to_last_active_level); break;
        case DALI_CLI_CMD_MAX:
            cmd_target_frame(t, id, dali_control_build_recall_max); break;
        case DALI_CLI_CMD_MIN:
            cmd_target_frame(t, id, dali_control_build_recall_min); break;
        case DALI_CLI_CMD_SCENE:        cmd_scene(t); break;
        case DALI_CLI_CMD_STATUS:       cmd_status(t); break;

        case DALI_CLI_CMD_QUERY:        cmd_query(t); break;
        case DALI_CLI_CMD_SPECIAL:      cmd_special(t); break;
        case DALI_CLI_CMD_CONFIG:       cmd_config(t); break;
        case DALI_CLI_CMD_CONFIG_DTR0:  cmd_config_dtr0(t); break;
        case DALI_CLI_CMD_ADDRESS:      cmd_address(t); break;

        case DALI_CLI_CMD_MEMREAD:      cmd_memread(t); break;
        case DALI_CLI_CMD_MEMINFO:      cmd_meminfo(t); break;
        case DALI_CLI_CMD_DEVMEM:       cmd_devmem(t); break;
        case DALI_CLI_CMD_DTRCHECK:     cmd_dtrcheck(t); break;

        case DALI_CLI_CMD_DT6:          cmd_dt6(t); break;
        case DALI_CLI_CMD_DT8:          cmd_dt8(t); break;

        case DALI_CLI_CMD_IQUERY:       cmd_iquery(t); break;
        case DALI_CLI_CMD_ICONFIG:      cmd_iconfig(t); break;
        case DALI_CLI_CMD_VENDOR:       cmd_vendor(t); break;

        case DALI_CLI_CMD_SCAN:         cmd_scan(); break;
        case DALI_CLI_CMD_DISCOVER:     cmd_discover(); break;
        case DALI_CLI_CMD_INVENTORY:    cmd_inventory(); break;
        case DALI_CLI_CMD_COMMISSION:   cmd_commission(t); break;
        case DALI_CLI_CMD_INSTANCES:    cmd_instances(t); break;
        case DALI_CLI_CMD_SENSOR:       cmd_sensor(t); break;
        case DALI_CLI_CMD_SMOKE:        cmd_smoke(t); break;
        case DALI_CLI_CMD_EVENTS:       cmd_events(); break;
        case DALI_CLI_CMD_FIND:         cmd_find(t); break;
        case DALI_CLI_CMD_EXPORT:       cmd_export(t); break;
        case DALI_CLI_CMD_IDENTIFY:     cmd_identify(t); break;
        case DALI_CLI_CMD_QUIESCENT:    cmd_quiescent(t); break;
        case DALI_CLI_CMD_BACKUP:       cmd_backup(t); break;
        case DALI_CLI_CMD_RULE:         cmd_rule(t); break;
        case DALI_CLI_CMD_LIGHT:        cmd_light(t); break;
        case DALI_CLI_CMD_RESTART:      cmd_restart(t); break;
        case DALI_CLI_CMD_RESTORE:      cmd_restore(t); break;
        case DALI_CLI_CMD_DEVINFO:      cmd_devinfo(t); break;

        case DALI_CLI_CMD_COUNT:
            break;
    }
}

#endif /* !DALI_HOST_BUILD */

/* ---------------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------------*/

/* Clear everything a session accumulates, so a new operator never inherits the
 * previous one's view of the bus. */
static void shell_reset_caches(void)
{
    s_trace_enabled = false;
    shell_last_rx_reset();
    shell_inventory_reset();
    shell_events_reset();
    shell_switch_mappings_reset();
    shell_input_cache_reset();
    shell_sensor_value_cache_reset();
    shell_capture_reset();
}

DaliError dali_shell_init(void)
{
    s_attached = false;
    memset(&s_session, 0, sizeof(s_session));
    shell_reset_caches();

    /*
     * Registered for the life of the firmware rather than per session: a
     * subscriber removed while the DALI task is running can still be entered
     * once more, and the handlers below are written to be harmless when nothing
     * is attached. See dali_scheduler.h.
     */
    DaliError err = dali_sched_add_trace_subscriber(dali_shell_on_trace, NULL);
    if (err != DALI_OK) {
        return err;
    }
    err = dali_sched_add_event_subscriber(dali_shell_on_event, NULL);
    if (err != DALI_OK) {
        return err;
    }

    return DALI_OK;
}

DaliError dali_shell_attach(const DaliShellSession *session)
{
    if (session == NULL || session->out.write == NULL ||
        !dali_transport_valid(&session->transport)) {
        return DALI_ERR_INVALID;
    }
    if (s_attached) {
        return DALI_ERR_BUSY;
    }

    s_session = *session;
    s_bus_claims = 0u;
#ifndef DALI_HOST_BUILD
    /* Recorded before the session goes live, so the very first foreign-task
     * write is already classified correctly. */
    s_session_task = xTaskGetCurrentTaskHandle();
#endif
    shell_deferred_reset();
    shell_line_reset();
    s_attached = true;
    shell_reset_caches();
    return DALI_OK;
}

void dali_shell_detach(void)
{
    /* Clear the attach flag before the binding: shell_printf() and
     * shell_sink_write() both test it, so no in-flight formatting can reach a
     * sink the front end has already torn down. */
    s_attached = false;
    memset(&s_session, 0, sizeof(s_session));
#ifndef DALI_HOST_BUILD
    s_session_task = NULL;
#endif
    shell_deferred_reset();
}

uint32_t dali_shell_pump_deferred_output(void)
{
    char line[SHELL_DEFERRED_LINE_MAX];

    while (s_attached && shell_deferred_pop(line, sizeof(line))) {
        if (s_session.out.write != NULL) {
            s_session.out.write(s_session.out.ctx, line);
        }
    }

    SHELL_DEFERRED_ENTER();
    uint32_t dropped   = s_deferred_dropped;
    s_deferred_dropped = 0u;
    SHELL_DEFERRED_EXIT();
    return dropped;
}

bool dali_shell_is_attached(void)
{
    return s_attached;
}

void dali_shell_write_banner(void)
{
    shell_printf("\r\nDALI-2 diagnostic shell. Type 'help' for commands.\r\n");
}

void dali_shell_write_prompt(void)
{
    shell_printf("> ");
}

void dali_shell_dispatch(const char *line)
{
    if (line == NULL || !s_attached) {
        return;
    }

#ifndef DALI_HOST_BUILD
    /* Diagnostic only; not for dev or main. */
    if (strncmp(line, "diag ", 5) == 0) {
        const char *what = line + 5;
        int which = strcmp(what, "capture") == 0 ? 0 : strcmp(what, "pin") == 0 ? 1 : strcmp(what, "gpio") == 0 ? 2 : -1;
        if (which < 0) shell_printf("diag capture | pin | gpio\r\n");
        else shell_printf("diag %s: %d\r\n", what, dali_diag_rx_source(which));
        return;
    }
#endif

    DaliCliTokens tokens;
    const DaliCliCommandSpec *spec = NULL;

    DaliCliResolveResult result = dali_cli_resolve(line, &tokens, &spec);
    if (result == DALI_CLI_RESOLVE_EMPTY) {
        return;
    }

    shell_printf("> %s\r\n", line);

    if (result != DALI_CLI_RESOLVE_OK) {
        dali_cli_report_resolve(&s_out, result, &tokens, spec);
        return;
    }

    /*
     * Policy is applied here rather than inside each handler so that a verb
     * cannot be reached by a path that forgot to ask. `special` checks its own
     * argument against dali_cli_special_is_commissioning() as well, because the
     * verb itself is permitted while nine of its names are not.
     */
    if (spec->id == DALI_CLI_CMD_COMMISSION &&
        !shell_policy_allows(DALI_SHELL_ALLOW_COMMISSION, spec->name)) {
        return;
    }
    if ((spec->id == DALI_CLI_CMD_RESET || spec->id == DALI_CLI_CMD_RESTART) &&
        !shell_policy_allows(DALI_SHELL_ALLOW_RESET, spec->name)) {
        return;
    }

    shell_execute(spec->id, &tokens);
}

bool dali_shell_feed_byte(uint8_t ch)
{
    /*
     * Swallow the LF of a CRLF pair. Without this a client that ends lines the
     * usual network way dispatches twice per line — once for the CR, once for
     * an empty line — and a front end that writes a prompt per dispatched line
     * emits two. That is invisible to a human, but it desynchronizes any client
     * that reads replies up to the prompt.
     */
    bool follows_cr = s_line_last_was_cr;
    s_line_last_was_cr = (ch == '\r');
    if (ch == '\n' && follows_cr) {
        return false;
    }

    if (ch == '\n' || ch == '\r') {
        if (s_line_overflowed) {
            /* Rejected whole rather than truncated: a clipped line can
             * otherwise become a different, valid command. */
            shell_printf("line too long (max %u)\r\n",
                         (unsigned)(DALI_SHELL_LINE_MAX - 1u));
            shell_line_reset();
            return true;
        }
        s_line[s_line_len] = '\0';
        s_line_len         = 0u;
        dali_shell_dispatch(s_line);
        return true;
    }

    if (ch == '\b' || ch == 127u) {
        if (s_line_len > 0u) {
            s_line_len--;
        }
        return false;
    }

    if (s_line_len < (DALI_SHELL_LINE_MAX - 1u)) {
        s_line[s_line_len++] = (char)ch;
    } else {
        s_line_overflowed = true;
    }
    return false;
}

bool dali_shell_trace_enabled(void)
{
    return s_trace_enabled;
}
