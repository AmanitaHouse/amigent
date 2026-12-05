/*
 * Reusable bounded SystemTags capture session (C-REQ-3 option D).
 * R94/R95/R96: finalize-before-materialise; shutdown ack ends shared ownership;
 * positive finite budget; uncertain sessions retained and admission-gated.
 *
 * resource_safe_ready() stays false. Bounded capture != arbitrary-command safety.
 */
#ifndef AMIGENT_BOUNDED_OUTPUT_CAPTURE_H
#define AMIGENT_BOUNDED_OUTPUT_CAPTURE_H

#include "bounded_output_fh.h"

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

#define AMIGENT_BOUND_HANDLER_STACK   4096UL
#define AMIGENT_BOUND_RUNNER_STACK    8192UL
#define AMIGENT_BOUND_CMD_STACK       65536UL
#define AMIGENT_BOUND_PROCESS_BAND    512UL
#define AMIGENT_BOUND_FH_BAND         128UL
#define AMIGENT_BOUND_DEFAULT_DOS_BUF 32UL
#define AMIGENT_BOUND_PROTOCOL_BAND   8192UL
#define AMIGENT_BOUND_ECHO_CAPTURE    32UL  /* ATEST_ORACLE_OK + trailing EOL */
#define AMIGENT_BOUND_UNCERTAIN_MAX   2UL
#define AMIGENT_BOUND_SAFETY_MARGIN   65536UL

/* Live uncertain sessions (buffers retained). Caps repeated leak accumulation. */
static volatile ULONG amigent_bound_uncertain_live;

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
    BOOL capture_complete;     /* finalize succeeded; store holds final bytes */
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
    BOOL err_stream_ok;        /* NIL: (or err FH) opened successfully */

    /* Authoritative post-flush evidence (set in finalize, before materialise). */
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

static ULONG amigent_bound_budget_bytes(ULONG ceiling)
{
    ULONG store = ceiling ? ceiling : 0;
    return store + store /* scratch materialisation twin */ +
           AMIGENT_BOUND_HANDLER_STACK + AMIGENT_BOUND_RUNNER_STACK +
           AMIGENT_BOUND_CMD_STACK + AMIGENT_BOUND_PROCESS_BAND +
           AMIGENT_BOUND_FH_BAND + AMIGENT_BOUND_DEFAULT_DOS_BUF +
           AMIGENT_BOUND_PROTOCOL_BAND;
}

static ULONG amigent_bound_echo_reserve(void)
{
    return amigent_bound_budget_bytes(AMIGENT_BOUND_ECHO_CAPTURE) +
           AMIGENT_BOUND_SAFETY_MARGIN;
}

/* Positive finite ceiling + simultaneous budget + uncertain gate + free mem. */
static BOOL amigent_bound_admit(ULONG ceiling, ULONG *budget_out)
{
    ULONG budget;
    ULONG free_mem;

    if (ceiling == 0)
        return FALSE;
    if (amigent_bound_uncertain_live >= AMIGENT_BOUND_UNCERTAIN_MAX)
        return FALSE;
    budget = amigent_bound_budget_bytes(ceiling);
    if (budget_out)
        *budget_out = budget;
    free_mem = AvailMem(MEMF_LARGEST);
    if (free_mem < budget + AMIGENT_BOUND_SAFETY_MARGIN)
        return FALSE;
    return TRUE;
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
        c->dead = TRUE;
        if (c->parent && c->parent_sig >= 0)
            Signal(c->parent, 1UL << c->parent_sig);
        return;
    }
    c->port = port;
    c->ready = TRUE;
    if (c->parent && c->parent_sig >= 0)
        Signal(c->parent, 1UL << c->parent_sig);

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
    c->port = NULL;
    c->dead = TRUE;
    if (c->parent && c->parent_sig >= 0)
        Signal(c->parent, 1UL << c->parent_sig);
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
    /* Retain store/dos_buf/handler — full capture state, not buffers alone. */
}

static void amigent_bound_signal_die(struct amigent_bounded_capture *c)
{
    if (!c || !c->handler || c->dead)
        return; /* already exited — do not signal stale pointer */
    c->die = TRUE;
    if (c->port)
        Signal(&c->handler->pr_Task, 1UL << c->port->mp_SigBit);
    else
        Signal(&c->handler->pr_Task, SIGBREAKF_CTRL_C);
}

static BPTR amigent_bounded_capture_open(struct amigent_bounded_capture *c,
                                         ULONG ceiling, ULONG store_cap,
                                         BOOL with_dos_buffer)
{
    struct FileHandle *fh;
    UBYTE *store = NULL;
    UBYTE *dosbuf = NULL;
    ULONG budget;

    if (!c || store_cap < ceiling || !amigent_bound_admit(ceiling, &budget))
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

    if (!amigent_bound_wait_flag(&c->ready, 250) || !c->port) {
        amigent_bound_signal_die(c);
        if (!c->dead && !amigent_bound_wait_flag(&c->dead, 250)) {
            amigent_bound_mark_uncertain(c);
            return (BPTR)0;
        }
        goto fail_after_dead;
    }

    fh = AllocDosObject(DOS_FILEHANDLE, NULL);
    if (!fh) {
        amigent_bound_signal_die(c);
        if (!c->dead && !amigent_bound_wait_flag(&c->dead, 250)) {
            amigent_bound_mark_uncertain(c);
            return (BPTR)0;
        }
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
 * R94: Flush/Close + shutdown ack; retain final store/sink evidence.
 * Does NOT free store. Does NOT materialise. Call materialise next, then release.
 */
static BOOL amigent_bounded_capture_finalize(struct amigent_bounded_capture *c)
{
    LONG flush_rc;
    BOOL close_rc;
    BOOL acked;

    if (!c || !c->usable || c->uncertain)
        return FALSE;

    if (c->fh_live && c->fh) {
        struct FileHandle *fh = BADDR(c->fh);
        if (fh->fh_Buf) {
            flush_rc = Flush(c->fh);
            c->flush_ok = (flush_rc != DOSFALSE) ? TRUE : FALSE;
        } else {
            c->flush_ok = TRUE;
        }
        /* Record authoritative bytes AFTER flush, BEFORE Close frees FH. */
        c->final_written = c->sink.written;
        c->final_rejected = c->rejected_bytes;
        c->final_tripped = c->sink.tripped;
        c->final_store_len = c->store_len;

        close_rc = Close(c->fh) ? TRUE : FALSE;
        c->close_ok = close_rc;
        c->fh = (BPTR)0;
        c->fh_live = FALSE;
    } else {
        c->flush_ok = FALSE;
        c->close_ok = FALSE;
        c->final_written = c->sink.written;
        c->final_rejected = c->rejected_bytes;
        c->final_tripped = c->sink.tripped;
        c->final_store_len = c->store_len;
    }

    amigent_bound_signal_die(c);
    acked = c->dead || amigent_bound_wait_flag(&c->dead, 250);
    c->shutdown_acked = acked;
    if (!acked) {
        amigent_bound_mark_uncertain(c);
        return FALSE;
    }

    /* Shutdown ack = final shared-state handover. No further handler access. */
    c->handler = NULL;
    c->port = NULL;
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

/* Free parent-owned buffers only after successful finalize (or failed open). */
static void amigent_bounded_capture_release(struct amigent_bounded_capture *c)
{
    if (!c)
        return;
    if (c->uncertain)
        return; /* retain full capture state */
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
