/*
 * Area C / C-REQ-3 option D spike: counting output sink for SystemTags capture.
 *
 * Intent: replace an unbounded SYS_Output file with a Write-path that fails
 * closed once a genuine byte ceiling is reached *during* capture.
 *
 * Host-testable core (this header): the admission decision for each Write.
 * Amiga integration (not runtime-verified here): DosPacket ACTION_WRITE
 * handler or equivalent FileHandle path that calls
 * amigent_bounded_sink_write() and returns a DOS write failure without
 * accepting bytes past the ceiling.
 *
 * Explicit non-goals of this spike:
 * - Host receive limits / post-exec size checks / timeouts (not C-REQ-3).
 * - Full daemon integration into amigentd runner_main.
 * - Claiming resource_safe_ready() == true.
 */
#ifndef AMIGENT_BOUNDED_OUTPUT_FH_H
#define AMIGENT_BOUNDED_OUTPUT_FH_H

#ifdef AMIGENT_BOUNDED_OUTPUT_HOST
typedef int BOOL;
typedef unsigned long ULONG;
typedef long LONG;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#else
#include <exec/types.h>
#endif

/* Prefer a storage-class fault so writers treat it as a full volume. */
#ifndef AMIGENT_BOUNDED_ERR_DISK_FULL
#define AMIGENT_BOUNDED_ERR_DISK_FULL 221 /* ERROR_DISK_FULL in dos/dos.h */
#endif

struct amigent_bounded_sink {
    ULONG max_bytes;     /* hard ceiling; 0 = refuse all writes */
    ULONG written;       /* accepted bytes so far */
    ULONG rejected;      /* bytes refused by the ceiling */
    LONG last_error;     /* 0 or AMIGENT_BOUNDED_ERR_DISK_FULL */
    BOOL tripped;        /* TRUE once a write was refused */
};

static void amigent_bounded_sink_init(struct amigent_bounded_sink *s, ULONG max_bytes)
{
    if (!s)
        return;
    s->max_bytes = max_bytes;
    s->written = 0;
    s->rejected = 0;
    s->last_error = 0;
    s->tripped = FALSE;
}

/*
 * Admit a Write of `len` bytes. On success, advances `written` by `len` and
 * returns `len`. On ceiling breach, accepts *no* bytes from this call, sets
 * tripped/last_error, and returns -1.
 *
 * Partial accepts are refused: a hard ceiling must not silently truncate a
 * single Write into a still-growing stream without a failure signal.
 */
static LONG amigent_bounded_sink_write(struct amigent_bounded_sink *s, ULONG len)
{
    ULONG room;

    if (!s)
        return -1;
    if (s->tripped) {
        s->rejected += len;
        s->last_error = AMIGENT_BOUNDED_ERR_DISK_FULL;
        return -1;
    }
    if (len == 0)
        return 0;
    if (s->written > s->max_bytes) {
        s->tripped = TRUE;
        s->last_error = AMIGENT_BOUNDED_ERR_DISK_FULL;
        s->rejected += len;
        return -1;
    }
    room = s->max_bytes - s->written;
    if (len > room) {
        s->tripped = TRUE;
        s->last_error = AMIGENT_BOUNDED_ERR_DISK_FULL;
        s->rejected += len;
        return -1;
    }
    s->written += len;
    s->last_error = 0;
    return (LONG)len;
}

static BOOL amigent_bounded_sink_within_ceiling(const struct amigent_bounded_sink *s)
{
    return s && s->written <= s->max_bytes;
}

#endif /* AMIGENT_BOUNDED_OUTPUT_FH_H */
