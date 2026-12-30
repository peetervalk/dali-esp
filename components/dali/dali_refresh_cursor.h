#ifndef DALI_REFRESH_CURSOR_H
#define DALI_REFRESH_CURSOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DALI_REFRESH_ADVANCE = 0,
    DALI_REFRESH_RETRY,
} DaliRefreshDisposition;

/* A set of registry entries, one bit each, so a registry holds at most this
 * many. */
#define DALI_REFRESH_MAX_ENTRIES 32u
#define DALI_REFRESH_ALL         0xFFFFFFFFu

typedef struct {
    uint8_t  next;
    bool     active;
    uint32_t visiting;   /* the entries this pass stops at */
    uint32_t requested;  /* the entries the next pass will */
} DaliRefreshCursor;

/* Step over the entries this pass was not asked for. */
static inline void dali_refresh_cursor_skip(DaliRefreshCursor *cursor,
                                            uint8_t count)
{
    while (cursor->next < count &&
           (cursor->next >= DALI_REFRESH_MAX_ENTRIES ||
            ((cursor->visiting >> cursor->next) & 1u) == 0u)) {
        cursor->next++;
    }
}

static inline void dali_refresh_cursor_prepare(DaliRefreshCursor *cursor,
                                               uint8_t count)
{
    if (cursor->active) {
        dali_refresh_cursor_skip(cursor, count);
        if (cursor->next >= count) {
            cursor->active = false;
            cursor->next = 0u;
        }
    }
    if (!cursor->active && cursor->requested != 0u) {
        cursor->visiting  = cursor->requested;
        cursor->requested = 0u;
        cursor->next      = 0u;
        dali_refresh_cursor_skip(cursor, count);
        cursor->active = cursor->next < count;
        if (!cursor->active) cursor->next = 0u;
    }
}

/* Ask for a pass over `entries`, one bit per registry index. Multiple requests
 * before a pass starts coalesce into that pass. A request made during a pass
 * guarantees one coalesced follow-up pass, over what was asked for meanwhile. */
static inline void dali_refresh_cursor_request_entries(DaliRefreshCursor *cursor,
                                                       uint32_t entries)
{
    if (cursor != NULL) cursor->requested |= entries;
}

/* Ask for a pass over every entry. */
static inline void dali_refresh_cursor_request(DaliRefreshCursor *cursor)
{
    dali_refresh_cursor_request_entries(cursor, DALI_REFRESH_ALL);
}

/* Returns the current registry index without advancing it. */
static inline bool dali_refresh_cursor_current(DaliRefreshCursor *cursor,
                                               uint8_t count,
                                               uint8_t *index_out)
{
    if (cursor == NULL || index_out == NULL) return false;
    dali_refresh_cursor_prepare(cursor, count);
    if (!cursor->active) return false;
    *index_out = cursor->next;
    return true;
}

/* Advance only after successful scheduler admission or an intentional skip.
 * RETRY retains the current index for the next pump call. */
static inline void dali_refresh_cursor_complete(DaliRefreshCursor *cursor,
                                                uint8_t count,
                                                DaliRefreshDisposition disposition)
{
    if (cursor == NULL || !cursor->active || disposition == DALI_REFRESH_RETRY) return;
    if (cursor->next < count) cursor->next++;
    dali_refresh_cursor_prepare(cursor, count);
}

static inline bool dali_refresh_cursor_is_active(const DaliRefreshCursor *cursor)
{
    return cursor != NULL && cursor->active;
}

static inline bool dali_refresh_cursor_has_pending_request(const DaliRefreshCursor *cursor)
{
    return cursor != NULL && cursor->requested != 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* DALI_REFRESH_CURSOR_H */
