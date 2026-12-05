/*
 * Reusable bounded SystemTags capture session (C-REQ-3 option D).
 *
 * Per-session ownership: no harness globals. Handler Wait(SIGBREAKF_CTRL_F)
 * then reads tc_UserData. Parent frees shared resources only after positive
 * shutdown acknowledgement. Uncertain shutdown => mark unusable; do not free
 * buffers the handler may still touch; do not reuse the session.
 *
 * FileHandle: fh_Buf is BPTR; fh_Pos/fh_End are offsets (-1 = unbuffered).
 * Close() deallocates the FileHandle — snapshot before Close; never touch
 * after Close; never FreeDosObject the FH.
 *
 * Overhead accounting (bytes):
 *   store_cap + dos_buf + HANDLER_STACK (4096) + PROCESS_BAND + FH_BAND
 *
 * Included by amigentd.c (classic m68k and Apollo -nostdlib) and the
 * standalone harness. resource_safe_ready() stays false until C-REQ-3 closes.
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

#define AMIGENT_BOUND_HANDLER_STACK 4096UL
#define AMIGENT_BOUND_PROCESS_BAND  512UL  /* Process/MsgPort fixed band */
#define AMIGENT_BOUND_FH_BAND       128UL  /* DosObject FileHandle band */
#define AMIGENT_BOUND_DEFAULT_DOS_BUF 32UL

struct amigent_bounded_capture {
    struct Task *parent;
    BYTE parent_sig;
    struct MsgPort *port;          /* handler-owned */
    struct Process *handler;
    volatile BOOL ready;
    volatile BOOL die;
    volatile BOOL dead;
    BOOL uncertain;                /* shutdown unacked — do not free/reuse */
    BOOL usable;                   /* FALSE after uncertain or completed free */

    struct amigent_bounded_sink sink;
    UBYTE *store;
    ULONG store_cap;
    ULONG store_len;
    UBYTE *dos_buf;
    ULONG dos_buf_size;
    BOOL with_dos_buffer;

    BPTR fh;                       /* valid only until close */
    BOOL fh_live;

    BOOL flush_ok;                 /* actual Flush outcome */
    BOOL close_ok;                 /* actual Close outcome */
    BOOL shutdown_acked;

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
    if (!c) {
        return;
    }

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
    c->uncertain = TRUE;
    c->usable = FALSE;
    c->shutdown_acked = FALSE;
    /* Leave store/dos_buf/handler uncleared — may still be referenced. */
}

/*
 * Start a capture session. On success returns a BPTR FileHandle owned by the
 * caller until amigent_bounded_capture_close(). store_cap must be >= ceiling
 * (accepted bytes are retained for evidence / scratch materialisation).
 *
 * Startup failures that leave a live handler without ack do NOT free shared
 * buffers; the session is marked uncertain/unusable.
 */
static BPTR amigent_bounded_capture_open(struct amigent_bounded_capture *c,
                                         ULONG ceiling, ULONG store_cap,
                                         BOOL with_dos_buffer)
{
    struct FileHandle *fh;
    UBYTE *store = NULL;
    UBYTE *dosbuf = NULL;

    if (!c || store_cap < ceiling)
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
        c->die = TRUE;
        if (c->port)
            Signal(&c->handler->pr_Task, 1UL << c->port->mp_SigBit);
        else
            Signal(&c->handler->pr_Task, SIGBREAKF_CTRL_C);
        if (!amigent_bound_wait_flag(&c->dead, 250)) {
            amigent_bound_mark_uncertain(c);
            return (BPTR)0;
        }
        /* Handler dead — safe to free below. */
        goto fail_after_dead;
    }

    fh = AllocDosObject(DOS_FILEHANDLE, NULL);
    if (!fh) {
        c->die = TRUE;
        Signal(&c->handler->pr_Task, 1UL << c->port->mp_SigBit);
        if (!amigent_bound_wait_flag(&c->dead, 250)) {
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
 * Flush (if buffered), snapshot sink/store, Close FH, require shutdown ack,
 * then free parent-owned buffers. Returns FALSE on uncertain shutdown (buffers
 * retained) or if session already unusable. Does not access FH after Close.
 *
 * flush_ok/close_ok record actual outcomes — never inferred from !tripped.
 */
static BOOL amigent_bounded_capture_close(struct amigent_bounded_capture *c)
{
    LONG flush_rc;
    BOOL close_rc;
    BOOL acked;

    if (!c || !c->usable)
        return FALSE;

    /* Snapshot metrics while store/sink still valid; before Close. */
    /* (callers read c->store_len / sink after return if acked) */

    if (c->fh_live && c->fh) {
        struct FileHandle *fh = BADDR(c->fh);

        if (fh->fh_Buf) {
            flush_rc = Flush(c->fh);
            c->flush_ok = (flush_rc != DOSFALSE) ? TRUE : FALSE;
        } else {
            c->flush_ok = TRUE; /* nothing to flush */
        }

        close_rc = Close(c->fh) ? TRUE : FALSE;
        c->close_ok = close_rc;
        c->fh = (BPTR)0;
        c->fh_live = FALSE;
        /* FH deallocated — do not touch fh / FreeDosObject. */
    } else {
        c->flush_ok = FALSE;
        c->close_ok = FALSE;
    }

    c->die = TRUE;
    if (c->handler && c->port)
        Signal(&c->handler->pr_Task, 1UL << c->port->mp_SigBit);
    else if (c->handler)
        Signal(&c->handler->pr_Task, SIGBREAKF_CTRL_C);

    acked = amigent_bound_wait_flag(&c->dead, 250);
    c->shutdown_acked = acked;
    if (!acked) {
        amigent_bound_mark_uncertain(c);
        return FALSE;
    }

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
    c->handler = NULL;
    c->usable = FALSE;
    return TRUE;
}

/*
 * Copy captured bytes after Flush and before Close frees them.
 * Safe only while fh still live or after flush snapshot into a caller buffer
 * taken before close. Preferred: call immediately before close while store live,
 * or use this mid-close helper that requires fh_live still true after flush.
 *
 * For daemon: call amigent_bounded_capture_materialise() before close to write
 * store into an owned scratch BPTR, then close.
 */
static LONG amigent_bounded_capture_copy(const struct amigent_bounded_capture *c,
                                         UBYTE *dst, ULONG dst_max)
{
    ULONG n;

    if (!c || !dst || !c->store)
        return 0;
    n = c->store_len;
    if (n > dst_max)
        n = dst_max;
    if (n)
        CopyMem(c->store, dst, n);
    return (LONG)n;
}

static BOOL amigent_bounded_capture_materialise(struct amigent_bounded_capture *c,
                                                BPTR out_file)
{
    LONG w;

    if (!c || !c->usable || !out_file)
        return FALSE;
    if (!c->store || c->store_len == 0)
        return TRUE;
    w = Write(out_file, c->store, (LONG)c->store_len);
    return w == (LONG)c->store_len;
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
