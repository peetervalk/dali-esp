#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "dali_event.h"
#include "dali_control.h"

/* ── Match key ────────────────────────────────────────────────────────────── */

/* Use in event_information to match any legacy data or Part-103 event. */
#define DALI_DISPATCH_EVENT_ANY    0xFFFFu
/* Backwards-compatible name for existing legacy dispatch tables. */
#define DALI_DISPATCH_OPCODE_ANY   DALI_DISPATCH_EVENT_ANY
/* Use in instance to match any Part-103 instance, including an absent one. */
#define DALI_DISPATCH_INSTANCE_ANY 0xFFu

/*
 * Selects which unsolicited frames trigger this entry.
 *
 * For BF6 / legacy couplers (DALI_EVENT_FRAME_LEGACY_16BIT):
 *   address_kind = DALI_EVENT_ADDRESS_GROUP, address = group number
 *   event_information = DALI_DISPATCH_EVENT_ANY (coupler encodes ON/OFF itself)
 *   instance     = DALI_DISPATCH_INSTANCE_ANY (not used for 16-bit frames)
 *
 * For phantom-address remapping (still LEGACY_16BIT, couplers reprogrammed):
 *   address_kind = DALI_EVENT_ADDRESS_SHORT, address = phantom short address
 *   event_information = DALI_DISPATCH_EVENT_ANY
 *   instance     = DALI_DISPATCH_INSTANCE_ANY
 *
 * Part-103 sources are projected onto the same five-field key as follows:
 *
 *   Device / Device-Instance:
 *     address_kind = DALI_EVENT_ADDRESS_SHORT
 *     address      = source device short address
 *
 *   Device-Group / Instance-Group:
 *     address_kind = DALI_EVENT_ADDRESS_GROUP
 *     address      = source device-group or instance-group number
 *
 *   Instance (no device or group identifier):
 *     address_kind = DALI_EVENT_ADDRESS_INVALID
 *     address      = ignored
 *
 * instance matches the canonical source instance when one is present; use
 * DALI_DISPATCH_INSTANCE_ANY when it is absent or irrelevant.
 * event_information matches all 10 Part-103 information bits (0x000-0x3FF).
 * For DT301, short press is 0x002 and double press is 0x005.
 *
 * Two Part-103 refinements, both off when zero, so a key built before they
 * existed matches exactly as it did:
 *
 *   group_kind narrows a GROUP key to device groups or to instance groups. The
 *   two number spaces are independent: instance group 3 and device group 3
 *   are unrelated, and DALI_DISPATCH_GROUP_EITHER matches both.
 *
 *   match_instance_type requires the event to carry instance_type. Schemes 0,
 *   1, 3 and 4 carry a type; Device/Instance (2) does not, so a typed key never
 *   matches a scheme-2 event.
 */
typedef enum {
    DALI_DISPATCH_GROUP_EITHER   = 0,
    DALI_DISPATCH_GROUP_DEVICE   = 1,
    DALI_DISPATCH_GROUP_INSTANCE = 2,
} DaliDispatchGroupKind;

typedef struct {
    DaliEventFrameKind   frame_kind;
    DaliEventAddressKind address_kind;
    uint8_t              address;
    uint16_t             event_information; /* exact value or DALI_DISPATCH_EVENT_ANY */
    uint8_t              instance;          /* exact value or DALI_DISPATCH_INSTANCE_ANY */
    DaliDispatchGroupKind group_kind;       /* GROUP keys only */
    bool                 match_instance_type;
    uint8_t              instance_type;     /* 0-31, when match_instance_type */
} DaliDispatchKey;

/* ── Actions ──────────────────────────────────────────────────────────────── */

typedef enum {
    /*
     * Observe a legacy 16-bit command frame and infer state without issuing any
     * DALI command, and apply it to the output target. A coupler's own target
     * needs no entry: dali_dispatch_follow() does the same for every command
     * frame. This is for state that belongs to a different target.
     */
    DALI_DISPATCH_ACTION_OBSERVE = 0,

    /*
     * Re-issue the same legacy command opcode or DAPC level received on the bus
     * to the output target. Only valid for DALI_EVENT_FRAME_LEGACY_16BIT.
     * Supports: DAPC levels 0-254, off, up, down, step-up, step-down,
     * recall-max, recall-min, step-down-and-off, on-and-step-up,
     * go-to-last-active-level, and go-to-scene N.
     *
     * Phantom-address use: coupler sends to a free address; ESP32 translates
     * to the real group. output target differs from the key address.
     */
    DALI_DISPATCH_ACTION_MIRROR,

    /* Always issue the named command regardless of input opcode. */
    DALI_DISPATCH_ACTION_RECALL_MAX,
    DALI_DISPATCH_ACTION_RECALL_MIN,
    DALI_DISPATCH_ACTION_OFF,
    DALI_DISPATCH_ACTION_GO_TO_LAST,
    DALI_DISPATCH_ACTION_DIM_UP,
    DALI_DISPATCH_ACTION_DIM_DOWN,
    DALI_DISPATCH_ACTION_SCENE,       /* set scene field in entry */

    /*
     * Stateful toggle: flip between RECALL_MAX and OFF using local bitmask.
     * Use for DALI-2 push buttons that send a press event per activation.
     * Not needed for BF6/phantom couplers — they carry ON/OFF in the frame.
     */
    DALI_DISPATCH_ACTION_TOGGLE,
} DaliDispatchAction;

/* ── Table entry ──────────────────────────────────────────────────────────── */

typedef struct {
    DaliDispatchKey    key;
    DaliTarget         output;
    DaliDispatchAction action;
    uint8_t            scene;  /* DALI_DISPATCH_ACTION_SCENE only; 0–15 */
} DaliDispatchEntry;

/* ── Toggle state ─────────────────────────────────────────────────────────── */

/*
 * Tracks on/off state per target for DALI_DISPATCH_ACTION_TOGGLE.
 * OBSERVE, MIRROR and dali_dispatch_follow() also update this so a mix of
 * legacy direct-control, phantom-translation, and TOGGLE entries stays
 * consistent.
 * Zero-initialize on startup; no persistence across power cycles.
 *
 * It holds what has happened on the bus: an observed frame at once, a
 * transmitted one only when the scheduler reports it sent. A TOGGLE decides
 * from this state with the actions still queued for the target applied on
 * top, so a second press before the first one's frame goes out still toggles
 * back.
 */
typedef struct {
    uint16_t group_on;  /* bit N = group N considered on */
    uint64_t short_on;  /* bit N = short address N considered on */
    bool     broadcast_on; /* broadcast target considered on */
} DaliDispatchToggleState;

/* ── Inferred state result ────────────────────────────────────────────────── */

/*
 * Inferred bus state produced by a successful dispatch action.
 * has_state is false when the resulting brightness cannot be inferred without
 * querying the bus (e.g. GO_TO_SCENE, RECALL_MIN, DIM_UP/DOWN, GO_TO_LAST).
 *
 * pending is true when the action transmits. The state above is then what the
 * bus will be in once the frame goes out, not what it is. Do not publish it:
 * it arrives again, through the DaliDispatchDoneCb, when the scheduler reports
 * the frame sent or failed. OBSERVE transmits nothing, so its result is final.
 */
typedef struct {
    bool       has_state;  /* false = brightness inference not possible */
    bool       matched;    /* true = a table entry fired (even if state unknown) */
    DaliTarget target;     /* output target that was commanded */
    bool       is_on;
    uint8_t    level;      /* DAPC level 1–254 when is_on; 0 when off */
    bool       pending;    /* true = queued; final state comes through done */
} DaliDispatchResult;

/*
 * Reports a transmitting action's outcome, from the scheduler's owner task.
 * result is DALI_OK once the frame has gone out, and the state is applied to
 * the toggle state before this is called. Otherwise result is the scheduler's
 * error, and the toggle state is left as it was. state is the inference
 * dali_dispatch_cb() returned as pending, with pending cleared.
 */
typedef void (*DaliDispatchDoneCb)(DaliError result,
                                   const DaliDispatchResult *state,
                                   void *ctx);

/* ── Toggle state helpers ─────────────────────────────────────────────────── */

/*
 * Seed a single target's on/off bit in toggle_state.
 * Call at boot after querying ACTUAL_LEVEL so TOGGLE entries start from the
 * correct physical state rather than defaulting to "all off".
 */
void dali_dispatch_seed_toggle(DaliDispatchToggleState *state,
                               DaliTarget               target,
                               bool                     is_on);

/* ── API ──────────────────────────────────────────────────────────────────── */

/*
 * Forget every action still waiting for its frame, without calling back. Call
 * after dali_sched_init(), before the first dispatch; a scheduler that has
 * been re-initialized will never complete what was queued on the old one.
 */
void dali_dispatch_init(void);

/*
 * Scan the table for the first entry whose key matches event, then execute
 * its action.
 *
 * OBSERVE transmits nothing: it updates toggle_state and result_out at once.
 * Every other action queues one frame and returns with result_out->pending
 * set. Its effect on toggle_state is applied only once the scheduler reports
 * that frame sent, and done is then called exactly once, with the outcome
 * either way. A frame that never reaches the bus changes nothing.
 *
 * Returns DALI_OK when a matching entry executes, or DALI_OK silently when no
 * entry matches. Returns DALI_ERR_INVALID for bad arguments or an unmappable
 * frame (e.g. MIRROR on DAPC level 0xFF), and the scheduler's error when the
 * frame was refused: nothing was queued, and done is not called.
 *
 * Must run on the scheduler's owner task, the one that calls dali_sched_run(),
 * because that is where the completions arrive. There is no lock.
 *
 * toggle_state may be NULL when the table contains no TOGGLE entries.
 * result_out   may be NULL when the caller does not need inferred state.
 * done         may be NULL when the caller does not need the outcome.
 */
DaliError dali_dispatch_cb(const DaliDispatchEntry  *table,
                           uint8_t                   count,
                           const DaliInputEvent     *event,
                           DaliDispatchToggleState  *toggle_state,
                           DaliDispatchResult       *result_out,
                           DaliDispatchDoneCb        done,
                           void                     *done_ctx);

/*
 * Follow a 16-bit command another master sent, with no table entry: work out
 * what it did to the target it names, as OBSERVE would, and apply that to
 * toggle_state. Transmits nothing.
 *
 * Returns true when the frame set or moved a level. result_out then has matched
 * set, and has_state when the level it left is known. Returns false, changing
 * nothing but result_out, for everything else: a query, a configuration
 * command, a Part 103 event, a NULL event.
 *
 * Call it after dali_dispatch_cb() for the same event. A TOGGLE keyed on a
 * coupler's frame, and acting on that frame's own target, decides from the
 * state before the press; following the frame first would hide it.
 *
 * Runs where dali_dispatch_cb() does. toggle_state and result_out may be NULL.
 */
bool dali_dispatch_follow(const DaliInputEvent    *event,
                          DaliDispatchToggleState *toggle_state,
                          DaliDispatchResult      *result_out);

/* dali_dispatch_cb() without a completion callback. */
DaliError dali_dispatch(const DaliDispatchEntry  *table,
                        uint8_t                   count,
                        const DaliInputEvent     *event,
                        DaliDispatchToggleState  *toggle_state,
                        DaliDispatchResult       *result_out);
