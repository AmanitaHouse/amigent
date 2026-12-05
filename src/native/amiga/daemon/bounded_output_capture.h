/*
 * Reusable bounded SystemTags capture session (C-REQ-3 option D).
 * R94/R95/R96 residual: authoritative final metrics after Flush+Close+handover;
 * unexpected Flush/Close fail closed; exclusive confined admit; overflow-safe
 * ceiling/budget; handler exit clears parent before dead ack.
 *
 * resource_safe_ready() stays false. Bounded capture != arbitrary-command safety.
 */
#ifndef AMIGENT_BOUNDED_OUTPUT_CAPTURE_H
#define AMIGENT_BOUNDED_OUTPUT_CAPTURE_H

#include "bounded_output_fh.h"

/* Pure arithmetic — available to host harness and native daemon. */
#define AMIGENT_BOUND_HANDLER_STACK   4096UL
#define AMIGENT_BOUND_RUNNER_STACK    8192UL
#define AMIGENT_BOUND_CMD_STACK       65536UL
#define AMIGENT_BOUND_PROCESS_BAND    512UL
#define AMIGENT_BOUND_FH_BAND         128UL
#define AMIGENT_BOUND_DEFAULT_DOS_BUF 32UL
#define AMIGENT_BOUND_PROTOCOL_BAND   8192UL
#define AMIGENT_BOUND_ECHO_CAPTURE    32UL
#define AMIGENT_BOUND_SAFETY_MARGIN   65536UL
#define AMIGENT_BOUND_CEILING_MAX     (256UL * 1024UL) /* explicit daemon max */
#define AMIGENT_BOUND_FIXED_OVERHEAD  (AMIGENT_BOUND_HANDLER_STACK + \
                                       AMIGENT_BOUND_RUNNER_STACK + \
                                       AMIGENT_BOUND_CMD_STACK + \
                                       AMIGENT_BOUND_PROCESS_BAND + \
                                       AMIGENT_BOUND_FH_BAND + \
                                       AMIGENT_BOUND_DEFAULT_DOS_BUF + \
                                       AMIGENT_BOUND_PROTOCOL_BAND)

/* Positive finite ceiling before any budget arithmetic. */
static BOOL amigent_bound_ceiling_ok(ULONG ceiling)
{
    return ceiling > 0 && ceiling <= AMIGENT_BOUND_CEILING_MAX;
}

/*
 * Overflow-safe simultaneous budget: 2*ceiling + fixed overhead.
 * Returns FALSE on overflow; never wraps.
 */
static BOOL amigent_bound_budget_bytes_safe(ULONG ceiling, ULONG *budget_out)
{
    ULONG twin;
    ULONG budget;

    if (!amigent_bound_ceiling_ok(ceiling))
        return FALSE;
    if (ceiling > (0xFFFFFFFFUL / 2UL))
        return FALSE;
    twin = ceiling + ceiling;
    if (twin < ceiling)
        return FALSE;
    if (twin > 0xFFFFFFFFUL - AMIGENT_BOUND_FIXED_OVERHEAD)
        return FALSE;
    budget = twin + AMIGENT_BOUND_FIXED_OVERHEAD;
    if (budget_out)
        *budget_out = budget;
    return TRUE;
}

static ULONG amigent_bound_budget_bytes(ULONG ceiling)
{
    ULONG budget = 0;

    if (!amigent_bound_budget_bytes_safe(ceiling, &budget))
        return 0;
    return budget;
}

static ULONG amigent_bound_echo_reserve(void)
{
    ULONG b = 0;

    if (!amigent_bound_budget_bytes_safe(AMIGENT_BOUND_ECHO_CAPTURE, &b))
        return 0;
    if (b > 0xFFFFFFFFUL - AMIGENT_BOUND_SAFETY_MARGIN)
        return 0;
    return b + AMIGENT_BOUND_SAFETY_MARGIN;
}

#ifndef AMIGENT_BOUNDED_OUTPUT_HOST

#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <dos/dostags.h>
#include <dos/dosextens.h>

#ifndef AMIGENT_SAVEDS
#define AMIGENT_SAVEDS
#endif

#ifndef ERROR_DISK_FULL
#define ERROR_DISK_FULL 221
#endif
#ifndef ERROR_ACTION_NOT_KNOWN
#define ERROR_ACTION_NOT_KNOWN 303
#endif
#ifndef ERROR_OBJECT_WRONG_TYPE
#define ERROR_OBJECT_WRONG_TYPE 212
#endif

/* Any unresolved uncertain session blocks all further confined admits. */
static volatile ULONG amigent_bound_uncertain_live;
/* Exclusive confined EXEC reservation held through transmission/cleanup/orphan. */
static volatile ULONG amigent_bound_confined_live;
/* Owner token (struct run *) bound to the live reservation. */
static volatile APTR amigent_bound_confined_owner;

struct amigent_bounded_capture {
    struct Task *parent;
    BYTE parent_sig;
    struct MsgPort *port;
    struct Process *handler;
    volatile BOOL ready;
    volatile BOOL die;
    volatile BOOL dead;
    BOOL uncertain;
    BOOL usable;
    BOOL capture_complete;
    BOOL materialise_ok;

    struct amigent_bounded_sink sink;
    UBYTE *store;
    ULONG store_cap;
    ULONG store_len;
    UBYTE *dos_buf;
    ULONG dos_buf_size;
    BOOL with_dos_buffer;

    BPTR fh;
    BOOL fh_live;

    BOOL flush_ok;
    BOOL close_ok;
    BOOL shutdown_acked;
    BOOL err_stream_ok;
    BOOL overflow_flush;       /* Flush failed because sink already tripped */
    BOOL unexpected_io_fail;   /* Flush/Close failed for a non-overflow reason */
    volatile BOOL parent_wait_armed; /* parent armed for ack Signal (Forbid sync) */

    ULONG final_written;
    ULONG final_rejected;
    BOOL final_tripped;
    ULONG final_store_len;
    LONG write_pkts;
    LONG end_pkts;
    LONG flush_pkts;
    LONG other_pkts;
    ULONG rejected_bytes;

    ULONG overhead_store;
    ULONG overhead_dos_buf;
    ULONG overhead_handler_stack;
    ULONG overhead_process_band;
    ULONG overhead_fh_band;
};

/*
 * Resource checks only (ceiling/budget/free mem). No exclusive-slot test.
 * Used by owned-reservation validation after a run already holds the slot.
 */
static BOOL amigent_bound_resources_ok(ULONG ceiling, ULONG *budget_out)
{
    ULONG budget = 0;
    ULONG free_mem;
    ULONG need;

    if (!amigent_bound_ceiling_ok(ceiling))
        return FALSE;
    if (!amigent_bound_budget_bytes_safe(ceiling, &budget))
        return FALSE;
    if (budget_out)
        *budget_out = budget;
    if (budget > 0xFFFFFFFFUL - AMIGENT_BOUND_SAFETY_MARGIN)
        return FALSE;
    need = budget + AMIGENT_BOUND_SAFETY_MARGIN;
    free_mem = AvailMem(MEMF_LARGEST);
    if (free_mem < need)
        return FALSE;
    return TRUE;
}

/* True when a *new* execution may attempt reserve (no live owner, no uncertainty). */
static BOOL amigent_bound_can_admit_new(void)
{
    return amigent_bound_uncertain_live == 0 && amigent_bound_confined_live == 0;
}

/*
 * New-execution admission: acquire exclusive reservation bound to owner.
 * Competing callers fail while the reservation is held.
 */
static BOOL amigent_bound_reserve(ULONG ceiling, ULONG *budget_out, APTR owner)
{
    if (!owner)
        return FALSE;
    if (amigent_bound_uncertain_live > 0)
        return FALSE;
    if (!amigent_bound_resources_ok(ceiling, budget_out))
        return FALSE;
    Forbid();
    if (amigent_bound_uncertain_live > 0 || amigent_bound_confined_live > 0) {
        Permit();
        return FALSE;
    }
    amigent_bound_confined_live = 1;
    amigent_bound_confined_owner = owner;
    Permit();
    return TRUE;
}

/*
 * Owned-reservation validation: owner may proceed; does not refuse own slot.
 * Still refuses on uncertainty or mismatched owner.
 */
static BOOL amigent_bound_owned_ok(ULONG ceiling, ULONG *budget_out, APTR owner)
{
    BOOL own;

    if (!owner)
        return FALSE;
    if (amigent_bound_uncertain_live > 0)
        return FALSE;
    Forbid();
    own = (amigent_bound_confined_live > 0 &&
           amigent_bound_confined_owner == owner);
    Permit();
    if (!own)
        return FALSE;
    return amigent_bound_resources_ok(ceiling, budget_out);
}

/* Release only if caller still owns the reservation. */
static void amigent_bound_release(APTR owner)
{
    if (!owner)
        return;
    Forbid();
    if (amigent_bound_confined_live > 0 && amigent_bound_confined_owner == owner) {
        amigent_bound_confined_live = 0;
        amigent_bound_confined_owner = NULL;
    }
    Permit();
}

static void amigent_bound_reply(struct DosPacket *dp, LONG res1, LONG res2)
{
    struct Message *mn = dp->dp_Link;
    dp->dp_Res1 = res1;
    dp->dp_Res2 = res2;
    mn->mn_Node.ln_Name = (char *)dp;
    PutMsg(dp->dp_Port, mn);
}

static void amigent_bound_handle_write(struct amigent_bounded_capture *c,
                                       struct DosPacket *dp)
{
    APTR buf = (APTR)dp->dp_Arg2;
    LONG len = dp->dp_Arg3;
    LONG n;

    c->write_pkts++;
    if (len < 0) {
        amigent_bound_reply(dp, -1, ERROR_OBJECT_WRONG_TYPE);
        return;
    }
    if (len == 0) {
        amigent_bound_reply(dp, 0, 0);
        return;
    }
    n = amigent_bounded_sink_write(&c->sink, (ULONG)len);
    if (n < 0) {
        c->rejected_bytes += (ULONG)len;
        amigent_bound_reply(dp, -1, ERROR_DISK_FULL);
        return;
    }
    if (c->store && c->store_len + (ULONG)len <= c->store_cap) {
        CopyMem(buf, c->store + c->store_len, (ULONG)len);
        c->store_len += (ULONG)len;
    }
    amigent_bound_reply(dp, len, 0);
}

static void amigent_bound_handle_packet(struct amigent_bounded_capture *c,
                                        struct DosPacket *dp)
{
    switch (dp->dp_Type) {
    case ACTION_WRITE:
        amigent_bound_handle_write(c, dp);
        break;
    case ACTION_READ:
        amigent_bound_reply(dp, 0, 0);
        break;
    case ACTION_FLUSH:
        c->flush_pkts++;
        if (c->sink.tripped)
            amigent_bound_reply(dp, DOSFALSE, ERROR_DISK_FULL);
        else
            amigent_bound_reply(dp, DOSTRUE, 0);
        break;
    case ACTION_END:
        c->end_pkts++;
        amigent_bound_reply(dp, DOSTRUE, 0);
        break;
    default:
        c->other_pkts++;
        amigent_bound_reply(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
        break;
    }
}

/*
 * R95: copy parent/sig, clear shared links, set dead (final handover), then
 * signal using locals only — never access capture state afterward.
 */
static void amigent_bound_handler_finish(struct amigent_bounded_capture *c)
{
    struct Task *parent;
    BYTE parent_sig;
    BOOL armed;

    if (!c)
        return;
    /*
     * Complete sync (not pointer snapshot alone): under Forbid, detach parent,
     * clear wait-arm, set dead, then Signal only if parent_wait_armed was set.
     * Preserve c->parent_sig until parent FreeSignal after acknowledgement.
     */
    Forbid();
    parent = c->parent;
    parent_sig = c->parent_sig;
    armed = c->parent_wait_armed;
    c->parent = NULL;
    c->parent_wait_armed = FALSE;
    c->port = NULL;
    c->handler = NULL;
    c->dead = TRUE;
    if (armed && parent && parent_sig >= 0)
        Signal(parent, 1UL << parent_sig);
    Permit();
}

static void AMIGENT_SAVEDS amigent_bound_handler_entry(void)
{
    struct amigent_bounded_capture *c;
    struct MsgPort *port;
    ULONG waitmask;

    Wait(SIGBREAKF_CTRL_F);
    c = (struct amigent_bounded_capture *)FindTask(NULL)->tc_UserData;
    if (!c)
        return;

    port = CreateMsgPort();
    if (!port) {
        c->ready = FALSE;
        amigent_bound_handler_finish(c);
        return;
    }
    c->port = port;
    {
        struct Task *parent;
        BYTE parent_sig;
        BOOL armed;

        Forbid();
        parent = c->parent;
        parent_sig = c->parent_sig;
        armed = c->parent_wait_armed;
        c->ready = TRUE;
        if (armed && parent && parent_sig >= 0)
            Signal(parent, 1UL << parent_sig);
        Permit();
    }

    waitmask = 1UL << port->mp_SigBit;
    while (!c->die) {
        Wait(waitmask | SIGBREAKF_CTRL_C);
        if (c->die)
            break;
        for (;;) {
            struct Message *msg = GetMsg(port);
            struct DosPacket *dp;
            if (!msg)
                break;
            dp = (struct DosPacket *)msg->mn_Node.ln_Name;
            if (dp)
                amigent_bound_handle_packet(c, dp);
        }
    }
    for (;;) {
        struct Message *msg = GetMsg(port);
        struct DosPacket *dp;
        if (!msg)
            break;
        dp = (struct DosPacket *)msg->mn_Node.ln_Name;
        if (dp)
            amigent_bound_reply(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    }
    DeleteMsgPort(port);
    /* Finish: clear parent links + dead ack; no further c accesses after return. */
    amigent_bound_handler_finish(c);
}

static BOOL amigent_bound_wait_flag(volatile BOOL *flag, ULONG timeout_ticks)
{
    ULONG i;
    for (i = 0; i < timeout_ticks; i++) {
        if (*flag)
            return TRUE;
        if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
            return FALSE;
        Delay(1);
    }
    return *flag ? TRUE : FALSE;
}

static void amigent_bound_clear(struct amigent_bounded_capture *c)
{
    ULONG i;
    UBYTE *p;
    if (!c)
        return;
    p = (UBYTE *)c;
    for (i = 0; i < sizeof(*c); i++)
        p[i] = 0;
    c->parent_sig = -1;
}

static void amigent_bound_mark_uncertain(struct amigent_bounded_capture *c)
{
    if (!c)
        return;
    if (!c->uncertain)
        amigent_bound_uncertain_live++;
    c->uncertain = TRUE;
    c->usable = FALSE;
    c->capture_complete = FALSE;
    c->shutdown_acked = FALSE;
    /*
     * Detach parent so a live handler cannot Signal a departed parent.
     * Preserve parent_sig until the parent FreeSignal after ack / abandon.
     * Clear wait-arm so finish will not Signal.
     */
    Forbid();
    c->parent = NULL;
    c->parent_wait_armed = FALSE;
    Permit();
}

static void amigent_bound_signal_die(struct amigent_bounded_capture *c)
{
    struct Process *handler;
    struct MsgPort *port;
    ULONG sigmask;
    BOOL use_port;

    if (!c)
        return;
    /*
     * R98: Forbid-synchronised die latch against handler/port retirement.
     * Do not Signal from a stale port pointer after the handler has cleared it.
     */
    Forbid();
    if (c->dead) {
        Permit();
        return;
    }
    handler = c->handler;
    if (!handler) {
        Permit();
        return;
    }
    c->die = TRUE;
    if (c->dead || c->handler != handler) {
        Permit();
        return;
    }
    port = c->port;
    use_port = (port != NULL);
    if (use_port)
        sigmask = 1UL << port->mp_SigBit;
    else
        sigmask = SIGBREAKF_CTRL_C;
    Permit();
    Signal(&handler->pr_Task, sigmask);
}

static BPTR amigent_bounded_capture_open(struct amigent_bounded_capture *c,
                                         ULONG ceiling, ULONG store_cap,
                                         BOOL with_dos_buffer, APTR owner)
{
    struct FileHandle *fh;
    UBYTE *store = NULL;
    UBYTE *dosbuf = NULL;
    ULONG budget;

    /* Owner must already hold the exclusive reservation (c_exec/reserve). */
    if (!c || store_cap < ceiling ||
        !amigent_bound_owned_ok(ceiling, &budget, owner))
        return (BPTR)0;

    amigent_bound_clear(c);
    amigent_bounded_sink_init(&c->sink, ceiling);
    c->usable = TRUE;
    c->parent = FindTask(NULL);
    c->parent_sig = AllocSignal(-1);
    if (c->parent_sig < 0) {
        c->usable = FALSE;
        return (BPTR)0;
    }
    SetSignal(0, 1UL << c->parent_sig);

    c->overhead_handler_stack = AMIGENT_BOUND_HANDLER_STACK;
    c->overhead_process_band = AMIGENT_BOUND_PROCESS_BAND;
    c->overhead_fh_band = AMIGENT_BOUND_FH_BAND;
    c->overhead_store = store_cap;
    c->overhead_dos_buf = with_dos_buffer ? AMIGENT_BOUND_DEFAULT_DOS_BUF : 0;
    c->with_dos_buffer = with_dos_buffer;

    store = AllocVec(store_cap, MEMF_PUBLIC | MEMF_CLEAR);
    if (!store)
        goto fail_sig_only;
    c->store = store;
    c->store_cap = store_cap;

    if (with_dos_buffer) {
        dosbuf = AllocVec(AMIGENT_BOUND_DEFAULT_DOS_BUF, MEMF_PUBLIC | MEMF_CLEAR);
        if (!dosbuf)
            goto fail_store_only;
        c->dos_buf = dosbuf;
        c->dos_buf_size = AMIGENT_BOUND_DEFAULT_DOS_BUF;
    }

    c->handler = CreateNewProcTags(
        NP_Entry, (ULONG)amigent_bound_handler_entry,
        NP_Name, (ULONG)"amigent-bound",
        NP_StackSize, AMIGENT_BOUND_HANDLER_STACK,
        NP_Priority, 5,
        NP_WindowPtr, -1,
        TAG_END);
    if (!c->handler)
        goto fail_after_allocs;

    c->handler->pr_Task.tc_UserData = c;
    Signal(&c->handler->pr_Task, SIGBREAKF_CTRL_F);

    Forbid();
    c->parent_wait_armed = TRUE;
    Permit();
    if (!amigent_bound_wait_flag(&c->ready, 250) || !c->port) {
        Forbid();
        c->parent_wait_armed = TRUE; /* re-arm for dead ack */
        Permit();
        amigent_bound_signal_die(c);
        if (!c->dead && !amigent_bound_wait_flag(&c->dead, 250)) {
            amigent_bound_mark_uncertain(c);
            return (BPTR)0;
        }
        Forbid();
        c->parent_wait_armed = FALSE;
        Permit();
        goto fail_after_dead;
    }

    Forbid();
    c->parent_wait_armed = FALSE;
    Permit();

    fh = AllocDosObject(DOS_FILEHANDLE, NULL);
    if (!fh) {
        Forbid();
        c->parent_wait_armed = TRUE;
        Permit();
        amigent_bound_signal_die(c);
        if (!c->dead && !amigent_bound_wait_flag(&c->dead, 250)) {
            amigent_bound_mark_uncertain(c);
            return (BPTR)0;
        }
        Forbid();
        c->parent_wait_armed = FALSE;
        Permit();
        goto fail_after_dead;
    }

    fh->fh_Type = c->port;
    fh->fh_Port = (struct MsgPort *)NULL;
    fh->fh_Args = 1;
    fh->fh_Func1 = fh->fh_Func2 = fh->fh_Func3 = 0;
    if (with_dos_buffer && dosbuf) {
        fh->fh_Buf = MKBADDR(dosbuf);
        fh->fh_Pos = 0;
        fh->fh_End = (LONG)AMIGENT_BOUND_DEFAULT_DOS_BUF;
    } else {
        fh->fh_Buf = (BPTR)0;
        fh->fh_Pos = -1;
        fh->fh_End = -1;
    }
    c->fh = MKBADDR(fh);
    c->fh_live = TRUE;
    return c->fh;

fail_after_dead:
    c->handler = NULL;
fail_after_allocs:
    if (c->dos_buf) {
        FreeVec(c->dos_buf);
        c->dos_buf = NULL;
    }
fail_store_only:
    if (c->store) {
        FreeVec(c->store);
        c->store = NULL;
    }
fail_sig_only:
    if (c->parent_sig >= 0) {
        FreeSignal(c->parent_sig);
        c->parent_sig = -1;
    }
    c->usable = FALSE;
    return (BPTR)0;
}

/*
 * R94 residual: Flush, Close, then handler ownership handover; only then latch
 * authoritative final_* metrics. Unexpected Flush/Close failure fails closed;
 * overflow-related Flush failure (already tripped) is recorded separately.
 */
static BOOL amigent_bounded_capture_finalize(struct amigent_bounded_capture *c)
{
    LONG flush_rc;
    BOOL close_rc;
    BOOL acked;
    BOOL had_buf;

    if (!c || !c->usable || c->uncertain)
        return FALSE;

    c->overflow_flush = FALSE;
    c->unexpected_io_fail = FALSE;

    if (c->fh_live && c->fh) {
        struct FileHandle *fh = BADDR(c->fh);
        had_buf = fh->fh_Buf ? TRUE : FALSE;
        if (had_buf) {
            flush_rc = Flush(c->fh);
            if (flush_rc == DOSFALSE) {
                if (c->sink.tripped) {
                    c->overflow_flush = TRUE;
                    c->flush_ok = FALSE;
                } else {
                    c->unexpected_io_fail = TRUE;
                    c->flush_ok = FALSE;
                }
            } else {
                c->flush_ok = TRUE;
            }
        } else {
            c->flush_ok = TRUE;
        }

        close_rc = Close(c->fh) ? TRUE : FALSE;
        c->close_ok = close_rc;
        c->fh = (BPTR)0;
        c->fh_live = FALSE;
        if (!close_rc)
            c->unexpected_io_fail = TRUE;
    } else {
        c->flush_ok = FALSE;
        c->close_ok = FALSE;
        c->unexpected_io_fail = TRUE;
    }

    Forbid();
    c->parent_wait_armed = TRUE;
    Permit();
    amigent_bound_signal_die(c);
    acked = c->dead || amigent_bound_wait_flag(&c->dead, 250);
    Forbid();
    c->parent_wait_armed = FALSE;
    Permit();
    c->shutdown_acked = acked;
    if (!acked) {
        amigent_bound_mark_uncertain(c);
        return FALSE;
    }

    /* Shutdown ack = final shared-state handover. Snapshot metrics only now. */
    c->handler = NULL;
    c->port = NULL;
    c->final_written = c->sink.written;
    c->final_rejected = c->rejected_bytes;
    c->final_tripped = c->sink.tripped;
    c->final_store_len = c->store_len;

    if (c->unexpected_io_fail) {
        c->capture_complete = FALSE;
        c->usable = FALSE;
        return FALSE;
    }

    c->capture_complete = TRUE;
    return TRUE;
}

static BOOL amigent_bounded_capture_materialise(struct amigent_bounded_capture *c,
                                                BPTR out_file)
{
    LONG w;

    if (!c || !c->capture_complete || c->uncertain || !out_file) {
        if (c)
            c->materialise_ok = FALSE;
        return FALSE;
    }
    if (!c->store || c->final_store_len == 0) {
        c->materialise_ok = TRUE;
        return TRUE;
    }
    w = Write(out_file, c->store, (LONG)c->final_store_len);
    c->materialise_ok = (w == (LONG)c->final_store_len) ? TRUE : FALSE;
    return c->materialise_ok;
}

static void amigent_bounded_capture_release(struct amigent_bounded_capture *c)
{
    if (!c)
        return;
    if (c->uncertain)
        return;
    if (c->store) {
        FreeVec(c->store);
        c->store = NULL;
        c->store_len = 0;
    }
    if (c->dos_buf) {
        FreeVec(c->dos_buf);
        c->dos_buf = NULL;
    }
    if (c->parent_sig >= 0) {
        FreeSignal(c->parent_sig);
        c->parent_sig = -1;
    }
    c->usable = FALSE;
    c->capture_complete = FALSE;
}

static LONG amigent_bounded_capture_copy_final(const struct amigent_bounded_capture *c,
                                               UBYTE *dst, ULONG dst_max)
{
    ULONG n;
    if (!c || !dst || !c->store || !c->capture_complete)
        return 0;
    n = c->final_store_len;
    if (n > dst_max)
        n = dst_max;
    if (n)
        CopyMem(c->store, dst, n);
    return (LONG)n;
}

static ULONG amigent_bounded_capture_overhead(const struct amigent_bounded_capture *c)
{
    if (!c)
        return 0;
    return c->overhead_store + c->overhead_dos_buf + c->overhead_handler_stack +
           c->overhead_process_band + c->overhead_fh_band;
}

#endif /* !AMIGENT_BOUNDED_OUTPUT_HOST */
#endif /* AMIGENT_BOUNDED_OUTPUT_CAPTURE_H */
