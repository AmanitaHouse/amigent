/*
 * R92/R93 — Standalone SystemTags + counting DOS FileHandle harness.
 *
 * Not production amigentd. resource_safe_ready stays false.
 *
 * R92: handler owns MsgPort/signal; readiness + shutdown handshakes;
 *      documented FileHandle buffer fields; Close() owns FH lifetime;
 *      no use-after-close; conservative free on uncertain shutdown.
 * R93: DOS Write exact/span/flood; SystemTags flood_writer; sticky overflow;
 *      Echo oracle (at most one trailing CR/LF/CRLF); separate alloc accounting;
 *      NIL: required; per-case metrics retained.
 */
#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <dos/dostags.h>
#include <dos/dosextens.h>
#include <string.h>

#include "../../../src/native/amiga/daemon/bounded_output_fh.h"

#define CEILING 64UL
#define STORE_CAP 160UL
#define DOS_BUF 32UL
#define HANDLER_FIXED_OVERHEAD 512UL /* MsgPort/Process/stack accounting band */
#define FLOOD_CHUNK 16UL
#define FLOOD_ROUNDS 8UL
#define ORACLE_CMD "C:Echo ATEST_ORACLE_OK"
#define ORACLE_OUT "ATEST_ORACLE_OK"
#define WRITER_CMD "bounded_flood_writer"

#ifndef ERROR_DISK_FULL
#define ERROR_DISK_FULL 221
#endif

struct shared_state {
    struct Task *parent;
    BYTE parent_sig;
    struct MsgPort *port; /* created in handler task */
    volatile BOOL ready;
    volatile BOOL die;
    volatile BOOL dead; /* shutdown acknowledgement */
    struct amigent_bounded_sink sink;
    UBYTE *store;
    ULONG store_cap;
    ULONG store_len;
    LONG write_pkts;
    LONG end_pkts;
    LONG flush_pkts;
    LONG other_pkts;
    ULONG accepted_bytes;
    ULONG rejected_bytes;
};

struct case_metrics {
    const char *name;
    LONG rc;
    ULONG written;
    ULONG rejected;
    BOOL tripped;
    LONG write_pkts;
    LONG end_pkts;
    LONG flush_pkts;
    ULONG captured_len;
    UBYTE captured[STORE_CAP];
    BOOL shutdown_acked;
    BOOL close_ok;
    BOOL flush_ok;
    BOOL setup_ok;
    ULONG alloc_store;
    ULONG alloc_dos_buf;
    ULONG alloc_handler_band;
    LONG np_error_note; /* 0=unused, 1=same-as-output attempted */
};

static struct shared_state g_sh;
static int g_failures;
static struct Library *DosBase;

static void fail(CONST_STRPTR msg)
{
    Printf((CONST_STRPTR) "FAIL: %s\n", (ULONG)msg);
    g_failures++;
}

static void expect(BOOL ok, CONST_STRPTR msg)
{
    if (!ok)
        fail(msg);
}

static void reply_packet(struct DosPacket *dp, LONG res1, LONG res2)
{
    struct Message *mn = dp->dp_Link;

    dp->dp_Res1 = res1;
    dp->dp_Res2 = res2;
    mn->mn_Node.ln_Name = (char *)dp;
    PutMsg(dp->dp_Port, mn);
}

static void handle_write(struct shared_state *s, struct DosPacket *dp)
{
    APTR buf = (APTR)dp->dp_Arg2;
    LONG len = dp->dp_Arg3;
    LONG n;

    s->write_pkts++;
    if (len < 0) {
        reply_packet(dp, -1, ERROR_OBJECT_WRONG_TYPE);
        return;
    }
    if (len == 0) {
        reply_packet(dp, 0, 0);
        return;
    }
    n = amigent_bounded_sink_write(&s->sink, (ULONG)len);
    if (n < 0) {
        s->rejected_bytes += (ULONG)len;
        reply_packet(dp, -1, ERROR_DISK_FULL);
        return;
    }
    s->accepted_bytes += (ULONG)len;
    if (s->store && s->store_len + (ULONG)len <= s->store_cap) {
        CopyMem(buf, s->store + s->store_len, (ULONG)len);
        s->store_len += (ULONG)len;
    }
    reply_packet(dp, len, 0);
}

static void handle_packet(struct shared_state *s, struct DosPacket *dp)
{
    switch (dp->dp_Type) {
    case ACTION_WRITE:
        handle_write(s, dp);
        break;
    case ACTION_READ:
        reply_packet(dp, 0, 0);
        break;
    case ACTION_FLUSH:
        s->flush_pkts++;
        if (s->sink.tripped)
            reply_packet(dp, DOSFALSE, ERROR_DISK_FULL);
        else
            reply_packet(dp, DOSTRUE, 0);
        break;
    case ACTION_END:
        s->end_pkts++;
        reply_packet(dp, DOSTRUE, 0);
        break;
    case ACTION_SEEK:
        s->other_pkts++;
        reply_packet(dp, -1, ERROR_ACTION_NOT_KNOWN);
        break;
    default:
        s->other_pkts++;
        reply_packet(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
        break;
    }
}

/* Handler task: owns MsgPort and its signal. */
static void handler_entry(void)
{
    struct shared_state *s = &g_sh;
    struct MsgPort *port;
    ULONG waitmask;

    port = CreateMsgPort();
    if (!port) {
        s->ready = FALSE;
        s->dead = TRUE;
        if (s->parent && s->parent_sig >= 0)
            Signal(s->parent, 1UL << s->parent_sig);
        return;
    }
    s->port = port;
    s->ready = TRUE;
    Signal(s->parent, 1UL << s->parent_sig);

    waitmask = 1UL << port->mp_SigBit;
    while (!s->die) {
        Wait(waitmask | SIGBREAKF_CTRL_C);
        if (s->die)
            break;
        for (;;) {
            struct Message *msg = GetMsg(port);
            struct DosPacket *dp;

            if (!msg)
                break;
            dp = (struct DosPacket *)msg->mn_Node.ln_Name;
            if (dp)
                handle_packet(s, dp);
        }
    }

    /* Drain outstanding packets before declaring dead. */
    for (;;) {
        struct Message *msg = GetMsg(port);
        struct DosPacket *dp;

        if (!msg)
            break;
        dp = (struct DosPacket *)msg->mn_Node.ln_Name;
        if (dp)
            reply_packet(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    }

    DeleteMsgPort(port);
    s->port = NULL;
    s->dead = TRUE;
    if (s->parent && s->parent_sig >= 0)
        Signal(s->parent, 1UL << s->parent_sig);
}

static BOOL wait_flag(volatile BOOL *flag, ULONG timeout_ticks)
{
    ULONG i;

    /*
     * Explicit readiness/shutdown handshake with a finite poll.
     * Do not Wait forever on a single Signal — a missed edge would hang.
     * Delay(1) here is only the poll interval, not a startup assumption.
     */
    for (i = 0; i < timeout_ticks; i++) {
        if (*flag)
            return TRUE;
        if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
            return FALSE;
        Delay(1);
    }
    return *flag ? TRUE : FALSE;
}

/* Store process for wake-up. */
static struct Process *g_handler_proc;

static BPTR open_bound_fh2(struct shared_state *s, ULONG ceiling, UBYTE **dos_buf_out,
                           ULONG *dos_buf_size, BOOL with_dos_buffer)
{
    struct FileHandle *fh;
    UBYTE *store;
    UBYTE *dosbuf = NULL;

    memset(s, 0, sizeof(*s));
    amigent_bounded_sink_init(&s->sink, ceiling);
    s->parent = FindTask(NULL);
    s->parent_sig = AllocSignal(-1);
    if (s->parent_sig < 0)
        return (BPTR)0;
    SetSignal(0, 1UL << s->parent_sig);

    store = AllocVec(STORE_CAP, MEMF_PUBLIC | MEMF_CLEAR);
    if (!store)
        goto fail_sig;
    s->store = store;
    s->store_cap = STORE_CAP;

    if (with_dos_buffer) {
        dosbuf = AllocVec(DOS_BUF, MEMF_PUBLIC | MEMF_CLEAR);
        if (!dosbuf)
            goto fail_store;
        *dos_buf_size = DOS_BUF;
    } else {
        *dos_buf_size = 0;
    }
    *dos_buf_out = dosbuf;

    g_handler_proc = CreateNewProcTags(
        NP_Entry, (ULONG)handler_entry,
        NP_Name, (ULONG) "bound-fh-h",
        NP_StackSize, 4096,
        NP_Priority, 5,
        NP_WindowPtr, -1,
        TAG_END);
    if (!g_handler_proc)
        goto fail_dosbuf;

    if (!wait_flag(&s->ready, 250) || !s->port) {
        s->die = TRUE;
        if (s->port)
            Signal(&g_handler_proc->pr_Task, 1UL << s->port->mp_SigBit);
        wait_flag(&s->dead, 250);
        fail((CONST_STRPTR) "handler ready handshake failed");
        goto fail_after_proc;
    }

    fh = AllocDosObject(DOS_FILEHANDLE, NULL);
    if (!fh) {
        s->die = TRUE;
        Signal(&g_handler_proc->pr_Task, 1UL << s->port->mp_SigBit);
        wait_flag(&s->dead, 250);
        goto fail_after_proc;
    }

    fh->fh_Type = s->port;
    fh->fh_Port = (struct MsgPort *)NULL;
    fh->fh_Args = 1;
    fh->fh_Func1 = fh->fh_Func2 = fh->fh_Func3 = 0;
    if (with_dos_buffer && dosbuf) {
        fh->fh_Buf = MKBADDR(dosbuf);
        fh->fh_Pos = 0;
        fh->fh_End = (LONG)DOS_BUF;
    } else {
        fh->fh_Buf = (BPTR)0;
        fh->fh_Pos = -1;
        fh->fh_End = -1;
    }
    return MKBADDR(fh);

fail_after_proc:
    g_handler_proc = NULL;
fail_dosbuf:
    if (dosbuf)
        FreeVec(dosbuf);
    *dos_buf_out = NULL;
fail_store:
    FreeVec(store);
    s->store = NULL;
fail_sig:
    FreeSignal(s->parent_sig);
    s->parent_sig = -1;
    return (BPTR)0;
}

static BOOL close_bound_session(BPTR fh_bptr, struct shared_state *s, UBYTE *dosbuf,
                               struct case_metrics *m)
{
    LONG flush_rc = DOSTRUE;
    BOOL close_rc;
    BOOL acked;

    /* Snapshot capture BEFORE Close — Close deallocates the FileHandle. */
    if (m && s->store) {
        m->captured_len = s->store_len < STORE_CAP ? s->store_len : STORE_CAP;
        if (m->captured_len)
            CopyMem(s->store, m->captured, m->captured_len);
        m->written = s->sink.written;
        m->rejected = s->rejected_bytes;
        m->tripped = s->sink.tripped;
        m->write_pkts = s->write_pkts;
        m->end_pkts = s->end_pkts;
        m->flush_pkts = s->flush_pkts;
    }

    if (fh_bptr) {
        struct FileHandle *fh = BADDR(fh_bptr);

        /* Flush if buffered */
        if (fh->fh_Buf) {
            flush_rc = Flush(fh_bptr);
            if (m)
                m->flush_ok = (flush_rc != DOSFALSE) || !s->sink.tripped;
        } else if (m) {
            m->flush_ok = TRUE;
        }

        close_rc = Close(fh_bptr) ? TRUE : FALSE;
        /* Close() deallocates FileHandle — do NOT FreeDosObject or touch fh. */
        fh_bptr = (BPTR)0;
        if (m)
            m->close_ok = close_rc;
    } else if (m) {
        m->close_ok = FALSE;
        m->flush_ok = FALSE;
    }

    s->die = TRUE;
    if (g_handler_proc && s->port)
        Signal(&g_handler_proc->pr_Task, 1UL << s->port->mp_SigBit);
    else if (g_handler_proc)
        Signal(&g_handler_proc->pr_Task, SIGBREAKF_CTRL_C);

    acked = wait_flag(&s->dead, 250);
    if (m)
        m->shutdown_acked = acked;

    if (!acked) {
        /* Uncertain termination — do not free shared buffers that handler
         * might still touch. Leak conservatively and fail the case. */
        fail((CONST_STRPTR) "handler shutdown unacked; refusing unsafe free");
        g_handler_proc = NULL;
        return FALSE;
    }

    /* Handler acknowledged dead — safe to free parent-owned buffers. */
    if (s->store) {
        FreeVec(s->store);
        s->store = NULL;
    }
    if (dosbuf)
        FreeVec(dosbuf);
    if (s->parent_sig >= 0) {
        FreeSignal(s->parent_sig);
        s->parent_sig = -1;
    }
    g_handler_proc = NULL;
    return TRUE;
}

/* At most one trailing CR, LF, or CRLF (oracle lock). */
static BOOL stdout_equals_oracle(const UBYTE *p, ULONG n)
{
    const char *want = ORACLE_OUT;
    ULONG wlen = strlen(want);

    if (n >= 2 && p[n - 2] == '\r' && p[n - 1] == '\n')
        n -= 2;
    else if (n >= 1 && (p[n - 1] == '\n' || p[n - 1] == '\r'))
        n -= 1;

    if (n != wlen)
        return FALSE;
    return memcmp(p, want, wlen) == 0;
}

static void print_metrics(const struct case_metrics *m)
{
    Printf((CONST_STRPTR) "  case=%s rc=%ld written=%lu rejected=%lu tripped=%ld "
                           "writes=%ld ends=%ld flush=%ld cap=%lu close=%ld "
                           "shut=%ld store=%lu dosbuf=%lu overhead=%lu\n",
           (ULONG)m->name, m->rc, m->written, m->rejected, (LONG)m->tripped,
           m->write_pkts, m->end_pkts, m->flush_pkts, m->captured_len,
           (LONG)m->close_ok, (LONG)m->shutdown_acked, m->alloc_store,
           m->alloc_dos_buf, m->alloc_handler_band);
}

static void case_dos_exact_and_span(void)
{
    struct case_metrics m;
    BPTR out;
    UBYTE *dosbuf = NULL;
    ULONG dos_sz = 0;
    UBYTE block[40];
    LONG w;

    memset(&m, 0, sizeof m);
    m.name = "dos_exact_span";
    m.alloc_store = STORE_CAP;
    m.alloc_dos_buf = 0;
    m.alloc_handler_band = HANDLER_FIXED_OVERHEAD;

    Printf((CONST_STRPTR) "CASE dos_exact_span\n");
    out = open_bound_fh2(&g_sh, 32, &dosbuf, &dos_sz, FALSE);
    if (!out) {
        m.setup_ok = FALSE;
        fail((CONST_STRPTR) "setup open_bound_fh");
        return;
    }
    m.setup_ok = TRUE;
    memset(block, 'B', sizeof block);

    w = Write(out, block, 32);
    expect(w == 32, (CONST_STRPTR) "exact 32 Write accepted");
    w = Write(out, block, 1);
    expect(w < 0, (CONST_STRPTR) "one-past Write rejected");
    expect(IoErr() == ERROR_DISK_FULL, (CONST_STRPTR) "IoErr disk full");

    /* Fresh session for spanning write */
    if (!close_bound_session(out, &g_sh, dosbuf, &m))
        return;
    print_metrics(&m);

    memset(&m, 0, sizeof m);
    m.name = "dos_span";
    m.alloc_store = STORE_CAP;
    m.alloc_handler_band = HANDLER_FIXED_OVERHEAD;
    out = open_bound_fh2(&g_sh, 10, &dosbuf, &dos_sz, FALSE);
    if (!out) {
        fail((CONST_STRPTR) "setup span");
        return;
    }
    w = Write(out, block, 6);
    expect(w == 6, (CONST_STRPTR) "prefix Write");
    w = Write(out, block, 5);
    expect(w < 0, (CONST_STRPTR) "spanning Write wholly rejected");
    expect(g_sh.sink.written == 6, (CONST_STRPTR) "no partial accept");
    close_bound_session(out, &g_sh, dosbuf, &m);
    print_metrics(&m);
}

static void case_echo_oracle(void)
{
    struct case_metrics m;
    BPTR out, nil;
    UBYTE *dosbuf = NULL;
    ULONG dos_sz = 0;
    LONG rc;

    memset(&m, 0, sizeof m);
    m.name = "echo_oracle";
    m.alloc_store = STORE_CAP;
    m.alloc_handler_band = HANDLER_FIXED_OVERHEAD;

    Printf((CONST_STRPTR) "CASE echo_oracle\n");
    nil = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    if (!nil) {
        fail((CONST_STRPTR) "NIL: unavailable — aborting oracle case");
        return;
    }
    out = open_bound_fh2(&g_sh, CEILING, &dosbuf, &dos_sz, FALSE);
    if (!out) {
        Close(nil);
        fail((CONST_STRPTR) "setup echo");
        return;
    }
    m.setup_ok = TRUE;
    /*
     * Documented SystemTags: NP_Error / NP_CloseError are filtered on some
     * implementations. Drive stdout only via SYS_Output; record that we do
     * not rely on NP_Error for capture.
     */
    m.np_error_note = 0;
    rc = SystemTags((CONST_STRPTR)ORACLE_CMD,
                    SYS_Input, nil,
                    SYS_Output, out,
                    NP_Name, (ULONG) "h-echo",
                    NP_StackSize, 8192,
                    NP_WindowPtr, -1,
                    TAG_END);
    m.rc = rc;
    Close(nil);
    if (!close_bound_session(out, &g_sh, dosbuf, &m))
        return;

    expect(m.rc == 0, (CONST_STRPTR) "Echo rc==0");
    expect(!m.tripped, (CONST_STRPTR) "Echo no overflow");
    expect(m.write_pkts > 0 || m.captured_len > 0, (CONST_STRPTR) "writes reached sink");
    expect(stdout_equals_oracle(m.captured, m.captured_len),
           (CONST_STRPTR) "exact Echo stdout");
    print_metrics(&m);
}

static void case_systemtags_flood_writer(void)
{
    struct case_metrics m;
    BPTR out, nil;
    UBYTE *dosbuf = NULL;
    ULONG dos_sz = 0;
    LONG rc;
    LONG sticky;

    memset(&m, 0, sizeof m);
    m.name = "systemtags_flood_writer";
    m.alloc_store = STORE_CAP;
    m.alloc_handler_band = HANDLER_FIXED_OVERHEAD;

    Printf((CONST_STRPTR) "CASE systemtags_flood_writer\n");
    nil = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    if (!nil) {
        fail((CONST_STRPTR) "NIL: unavailable — aborting flood case");
        return;
    }
    out = open_bound_fh2(&g_sh, CEILING, &dosbuf, &dos_sz, FALSE);
    if (!out) {
        Close(nil);
        fail((CONST_STRPTR) "setup flood");
        return;
    }
    m.setup_ok = TRUE;
    rc = SystemTags((CONST_STRPTR)WRITER_CMD,
                    SYS_Input, nil,
                    SYS_Output, out,
                    NP_Name, (ULONG) "h-flood",
                    NP_StackSize, 8192,
                    NP_WindowPtr, -1,
                    TAG_END);
    m.rc = rc;
    /* Sticky overflow independent of command rc */
    sticky = Write(out, (APTR) "Z", 1);
    expect(sticky < 0, (CONST_STRPTR) "sticky Write fails after flood");
    expect(g_sh.sink.tripped, (CONST_STRPTR) "overflow sticky");
    Close(nil);
    if (!close_bound_session(out, &g_sh, dosbuf, &m))
        return;

    expect(m.tripped, (CONST_STRPTR) "flood tripped ceiling");
    expect(m.written <= CEILING, (CONST_STRPTR) "written within ceiling");
    expect(m.captured_len <= CEILING, (CONST_STRPTR) "captured within ceiling");
    /* rc may be 0 or error — do not equate Write failure with termination. */
    Printf((CONST_STRPTR) "  flood_writer rc=%ld (Write-fail != termination)\n", m.rc);
    print_metrics(&m);
}

static void case_buffered_flush(void)
{
    struct case_metrics m;
    BPTR out;
    UBYTE *dosbuf = NULL;
    ULONG dos_sz = 0;
    UBYTE block[20];
    LONG w;

    memset(&m, 0, sizeof m);
    m.name = "buffered_flush";
    m.alloc_store = STORE_CAP;
    m.alloc_dos_buf = DOS_BUF;
    m.alloc_handler_band = HANDLER_FIXED_OVERHEAD;

    Printf((CONST_STRPTR) "CASE buffered_flush\n");
    out = open_bound_fh2(&g_sh, 24, &dosbuf, &dos_sz, TRUE);
    if (!out) {
        fail((CONST_STRPTR) "setup buffered");
        return;
    }
    m.setup_ok = TRUE;
    memset(block, 'C', sizeof block);
    /* Fill under ceiling via Write; buffer may delay packets until Flush/Close */
    w = Write(out, block, 20);
    expect(w == 20 || w > 0, (CONST_STRPTR) "buffered Write progressed");
    w = Write(out, block, 20); /* may trip on flush */
    (void)w;
    if (!close_bound_session(out, &g_sh, dosbuf, &m))
        return;
    expect(m.written <= 24, (CONST_STRPTR) "buffered path respects ceiling");
    print_metrics(&m);
}

static void case_alloc_accounting(void)
{
    Printf((CONST_STRPTR) "CASE alloc_accounting\n");
    Printf((CONST_STRPTR) "  store_cap=%lu dos_buf=%lu handler_band=%lu "
                          "(accounted separately; not double-counted)\n",
           STORE_CAP, DOS_BUF, HANDLER_FIXED_OVERHEAD);
    expect(STORE_CAP + DOS_BUF + HANDLER_FIXED_OVERHEAD < 4096,
           (CONST_STRPTR) "capture alloc band modest");
}

int main(void)
{
    struct Library *base;

    g_failures = 0;
    base = OpenLibrary((CONST_STRPTR) "dos.library", 0);
    if (!base) {
        /* Cannot Printf without dos — silent fail */
        return RETURN_FAIL;
    }
    DosBase = base;

    /* Suppress DOS requesters ("Volume is full") for ERROR_DISK_FULL replies. */
    ((struct Process *)FindTask(NULL))->pr_WindowPtr = (APTR)-1L;

    Printf((CONST_STRPTR) "bounded_output_systemtags_harness R92/R93 ceiling=%lu\n",
           CEILING);
    Printf((CONST_STRPTR) "dos.library version=%ld revision=%ld\n",
           (LONG)DosBase->lib_Version, (LONG)DosBase->lib_Revision);

    case_alloc_accounting();
    case_dos_exact_and_span();
    case_buffered_flush();
    case_echo_oracle();
    case_systemtags_flood_writer();

    CloseLibrary(DosBase);

    if (g_failures) {
        Printf((CONST_STRPTR) "%ld FAIL\n", (LONG)g_failures);
        return RETURN_FAIL;
    }
    Printf((CONST_STRPTR) "ALL PASS\n");
    return RETURN_OK;
}
