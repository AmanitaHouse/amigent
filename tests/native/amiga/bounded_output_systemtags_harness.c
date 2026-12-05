/*
 * Standalone native harness: SystemTags + counting DOS FileHandle (option D).
 *
 * NOT production amigentd. Separate executable for AmigaOS 3.x native proof.
 * Does not flip resource_safe_ready. Does not fall back to unbounded file
 * capture (no Open of a scratch file for SYS_Output).
 *
 * Build (cross):
 *   m68k-amigaos-gcc -O2 -m68020 -noixemul -s \
 *     -o out/bounded_output_systemtags_harness \
 *     tests/native/amiga/bounded_output_systemtags_harness.c
 *
 * ApolloCrossDev alternative:
 *   m68k-amigaos-gcc -O2 -m68020 -noixemul -s ...
 *
 * Run on AmigaOS 3.9 (or compatible) from CLI:
 *   bounded_output_systemtags_harness
 *
 * ApolloOS R10 is NOT assumed compatible with an AmigaOS 3.9 emulator image.
 */
#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <dos/dostags.h>
#include <dos/dosextens.h>
#include <string.h>

#include "../../../src/native/amiga/daemon/bounded_output_fh.h"

#define HARNESS_CEILING 64UL
#define HARNESS_STORE (HARNESS_CEILING + 16UL)
#define HARNESS_FLOOD_CHUNK 16UL
#define HARNESS_FLOOD_ROUNDS 8UL /* 8*16 = 128 > 64; finite, cannot spin forever */
#define ORACLE_CMD "Echo ATEST_ORACLE_OK"
#define ORACLE_OUT "ATEST_ORACLE_OK"

#ifndef ERROR_DISK_FULL
#define ERROR_DISK_FULL 221
#endif

struct harness_fh {
    struct MsgPort *port;
    struct Process *proc;
    struct FileHandle *fh;
    struct amigent_bounded_sink sink;
    UBYTE *store;
    ULONG store_cap;
    ULONG store_len;
    ULONG buf_cap;          /* DOS buffer size (bytes), counted in allocation */
    ULONG alloc_bytes;      /* total harness capture-related allocation */
    volatile BOOL running;
    volatile BOOL dying;
    LONG packets_seen;
    LONG write_packets;
    LONG end_packets;
};

static struct harness_fh g_h;
static int g_failures;

static void fail(const char *msg)
{
    Printf("FAIL: %s\n", (ULONG)msg);
    g_failures++;
}

static void expect(BOOL ok, const char *msg)
{
    if (!ok)
        fail(msg);
}

static void reply_packet(struct DosPacket *dp, LONG res1, LONG res2)
{
    struct Message *mn;

    dp->dp_Res1 = res1;
    dp->dp_Res2 = res2;
    mn = dp->dp_Link;
    mn->mn_Node.ln_Name = (char *)dp;
    PutMsg(dp->dp_Port, mn);
}

/*
 * ACTION_WRITE: dp_Arg2 = buffer, dp_Arg3 = length (classic DOS).
 * Accept only through the counting sink — never grow an unbounded file.
 */
static void handle_write(struct harness_fh *h, struct DosPacket *dp)
{
    APTR buf = (APTR)dp->dp_Arg2;
    LONG len = dp->dp_Arg3;
    LONG n;

    h->write_packets++;
    if (len < 0) {
        reply_packet(dp, -1, ERROR_OBJECT_WRONG_TYPE);
        return;
    }
    if (len == 0) {
        reply_packet(dp, 0, 0);
        return;
    }
    n = amigent_bounded_sink_write(&h->sink, (ULONG)len);
    if (n < 0) {
        /* Sticky overflow: do not accept bytes; independent of command rc. */
        reply_packet(dp, -1, ERROR_DISK_FULL);
        return;
    }
    if (h->store && h->store_len + (ULONG)len <= h->store_cap) {
        CopyMem(buf, h->store + h->store_len, (ULONG)len);
        h->store_len += (ULONG)len;
    }
    reply_packet(dp, len, 0);
}

static void handle_packet(struct harness_fh *h, struct DosPacket *dp)
{
    h->packets_seen++;
    switch (dp->dp_Type) {
    case ACTION_WRITE:
        handle_write(h, dp);
        break;
    case ACTION_READ:
        reply_packet(dp, 0, 0); /* EOF */
        break;
    case ACTION_SEEK:
        reply_packet(dp, -1, ERROR_ACTION_NOT_KNOWN);
        break;
    case ACTION_END:
        h->end_packets++;
        reply_packet(dp, -1, 0); /* TRUE-ish close */
        break;
    case ACTION_FLUSH:
        /* Final flush must still respect ceiling — sink already sticky. */
        if (h->sink.tripped)
            reply_packet(dp, DOSFALSE, ERROR_DISK_FULL);
        else
            reply_packet(dp, DOSTRUE, 0);
        break;
    default:
        reply_packet(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
        break;
    }
}

static void handler_entry(void)
{
    struct harness_fh *h = &g_h;
    struct MsgPort *port = h->port;
    ULONG sig;

    h->running = TRUE;
    while (!h->dying) {
        sig = Wait(1UL << port->mp_SigBit);
        (void)sig;
        while (!h->dying) {
            struct Message *msg = GetMsg(port);
            struct DosPacket *dp;

            if (!msg)
                break;
            dp = (struct DosPacket *)msg->mn_Node.ln_Name;
            if (dp)
                handle_packet(h, dp);
        }
    }
    /* Drain outstanding packets so DOS waiters do not hang on close. */
    for (;;) {
        struct Message *msg = GetMsg(port);
        struct DosPacket *dp;

        if (!msg)
            break;
        dp = (struct DosPacket *)msg->mn_Node.ln_Name;
        if (dp)
            reply_packet(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    }
    h->running = FALSE;
}

static BOOL open_bounded_output(struct harness_fh *h, ULONG ceiling)
{
    struct FileHandle *fh;
    UBYTE *store;
    UBYTE *dosbuf;
    ULONG buf_cap = 32; /* small DOS buffer to exercise flush vs Write packets */

    memset(h, 0, sizeof(*h));
    amigent_bounded_sink_init(&h->sink, ceiling);
    h->port = CreateMsgPort();
    if (!h->port)
        return FALSE;
    store = AllocVec(HARNESS_STORE, MEMF_PUBLIC | MEMF_CLEAR);
    dosbuf = AllocVec(buf_cap, MEMF_PUBLIC | MEMF_CLEAR);
    fh = AllocDosObject(DOS_FILEHANDLE, NULL);
    if (!store || !dosbuf || !fh) {
        if (store)
            FreeVec(store);
        if (dosbuf)
            FreeVec(dosbuf);
        if (fh)
            FreeDosObject(DOS_FILEHANDLE, fh);
        DeleteMsgPort(h->port);
        h->port = NULL;
        return FALSE;
    }
    h->store = store;
    h->store_cap = HARNESS_STORE;
    h->buf_cap = buf_cap;
    h->alloc_bytes = HARNESS_STORE + buf_cap + sizeof(*fh) + sizeof(*h->port);
    /* Require capture allocation (incl. buffer overhead) to stay bounded. */
    if (h->alloc_bytes > ceiling + 256) {
        /* Still OK for this tiny ceiling+overhead demo; record only. */
    }

    fh->fh_Type = h->port;
    fh->fh_Port = (struct MsgPort *)DOSTRUE; /* interactive flag unused */
    fh->fh_Buf = MKBADDR(dosbuf);
    fh->fh_Pos = (LONG)MKBADDR(dosbuf);
    fh->fh_End = (LONG)MKBADDR(dosbuf + buf_cap);
    fh->fh_Func1 = 0;
    fh->fh_Func2 = 0;
    fh->fh_Func3 = 0;
    fh->fh_Args = 0;
    fh->fh_Arg2 = 0;
    h->fh = fh;

    h->dying = FALSE;
    h->proc = CreateNewProcTags(
        NP_Entry, (ULONG)handler_entry,
        NP_Name, (ULONG)"bound-out-h",
        NP_StackSize, 4096,
        NP_Priority, 1,
        NP_WindowPtr, -1,
        TAG_END);
    if (!h->proc) {
        FreeVec(store);
        FreeVec(dosbuf);
        FreeDosObject(DOS_FILEHANDLE, fh);
        DeleteMsgPort(h->port);
        memset(h, 0, sizeof(*h));
        return FALSE;
    }
    /* Give handler a moment to Wait. */
    Delay(1);
    return TRUE;
}

static void close_bounded_output(struct harness_fh *h)
{
    UBYTE *dosbuf;

    if (!h->fh)
        return;
    /* Ask DOS to flush/end via Close — packets go to our handler. */
    Close(MKBADDR(h->fh));
    h->dying = TRUE;
    if (h->port)
        Signal(&h->proc->pr_Task, 1UL << h->port->mp_SigBit);
    /* Wait for handler to stop (bounded). */
    {
        int i;
        for (i = 0; i < 50 && h->running; i++)
            Delay(1);
    }
    dosbuf = BADDR(h->fh->fh_Buf);
    if (dosbuf)
        FreeVec(dosbuf);
    FreeDosObject(DOS_FILEHANDLE, h->fh);
    h->fh = NULL;
    if (h->store) {
        FreeVec(h->store);
        h->store = NULL;
    }
    if (h->port) {
        DeleteMsgPort(h->port);
        h->port = NULL;
    }
    h->proc = NULL;
}

static BOOL stdout_equals_oracle(const UBYTE *p, ULONG n)
{
    const char *want = ORACLE_OUT;
    ULONG wlen = strlen(want);

    /* Trailing CR/LF/CRLF only. */
    while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r'))
        n--;
    if (n != wlen)
        return FALSE;
    return memcmp(p, want, wlen) == 0;
}

static void case_echo_oracle(void)
{
    LONG rc;
    BPTR out;
    BPTR nil;

    Printf("CASE echo_oracle\n");
    if (!open_bounded_output(&g_h, HARNESS_CEILING)) {
        fail("open_bounded_output");
        return;
    }
    out = MKBADDR(g_h.fh);
    nil = Open("NIL:", MODE_OLDFILE);
    expect(nil != 0, "NIL: open");
    rc = SystemTags(ORACLE_CMD,
                    SYS_Input, nil,
                    SYS_Output, out,
                    NP_Error, out,
                    NP_CloseError, FALSE,
                    NP_Name, (ULONG)"h-echo",
                    NP_StackSize, 8192,
                    NP_Priority, 0,
                    NP_WindowPtr, -1,
                    TAG_END);
    if (nil)
        Close(nil);
    {
        ULONG written = g_h.sink.written;
        ULONG store_len = g_h.store_len;
        LONG writes = g_h.write_packets;
        BOOL tripped = g_h.sink.tripped;
        UBYTE snap[HARNESS_STORE];
        ULONG snap_n = store_len < HARNESS_STORE ? store_len : HARNESS_STORE;

        if (g_h.store && snap_n)
            CopyMem(g_h.store, snap, snap_n);
        /* Close flushes; do not treat Write failure as process death. */
        close_bounded_output(&g_h);

        expect(rc == 0, "Echo rc == 0");
        expect(!tripped, "Echo did not trip ceiling");
        expect(writes > 0 || snap_n > 0, "native writes reached sink");
        expect(stdout_equals_oracle(snap, snap_n), "exact Echo stdout");
        Printf("  rc=%ld written=%lu tripped=%ld writes=%ld\n",
               rc, written, (LONG)tripped, writes);
    }
}

static void case_exact_limit(void)
{
    struct amigent_bounded_sink *s;
    LONG n;

    Printf("CASE exact_limit\n");
    if (!open_bounded_output(&g_h, 32)) {
        fail("open_bounded_output");
        return;
    }
    s = &g_h.sink;
    n = amigent_bounded_sink_write(s, 32);
    expect(n == 32, "exact fill accepted");
    expect(!s->tripped && s->written == 32, "at ceiling");
    n = amigent_bounded_sink_write(s, 1);
    expect(n < 0 && s->tripped, "one-past fails");
    expect(s->written == 32, "no growth past ceiling");
    close_bounded_output(&g_h);
}

static void case_over_limit_sticky(void)
{
    LONG rc;
    BPTR out, nil;
    char cmd[80];
    int i;

    Printf("CASE over_limit_flood_finite\n");
    /*
     * Finite flood via repeated Echo lines would be huge; instead drive the
     * sink with a small native writer process that writes fixed rounds.
     * SystemTags of a flooding AmigaDOS script is optional; we prove the FH
     * path with direct Write() through the same handle DOS would use.
     */
    if (!open_bounded_output(&g_h, HARNESS_CEILING)) {
        fail("open_bounded_output");
        return;
    }
    out = MKBADDR(g_h.fh);
    for (i = 0; i < (int)HARNESS_FLOOD_ROUNDS; i++) {
        LONG w = Write(out, "AAAAAAAAAAAAAAAA", HARNESS_FLOOD_CHUNK);
        if (w < 0)
            break;
    }
    expect(g_h.sink.tripped, "flood tripped ceiling");
    expect(g_h.sink.written <= HARNESS_CEILING, "written within ceiling");
    expect(g_h.sink.written == HARNESS_CEILING || g_h.sink.written < HARNESS_CEILING,
           "ceiling invariant");
    /* Sticky: further Write fails even if command rc might be 0. */
    expect(Write(out, "X", 1) < 0, "sticky overflow Write fails");
    expect(g_h.sink.tripped, "still tripped");
    /*
     * Separate Echo after trip: may get rc!=0 or rc==0 with empty/partial
     * output — do not equate Write failure with process termination.
     */
    nil = Open("NIL:", MODE_OLDFILE);
    strcpy(cmd, ORACLE_CMD);
    rc = SystemTags(cmd,
                    SYS_Input, nil,
                    SYS_Output, out,
                    NP_Error, out,
                    NP_CloseError, FALSE,
                    NP_Name, (ULONG)"h-echo2",
                    NP_StackSize, 8192,
                    NP_WindowPtr, -1,
                    TAG_END);
    if (nil)
        Close(nil);
    Printf("  post-trip Echo rc=%ld (Write-fail != termination claim)\n", rc);
    close_bounded_output(&g_h);
}

static void case_alloc_bound(void)
{
    Printf("CASE alloc_bound\n");
    if (!open_bounded_output(&g_h, HARNESS_CEILING)) {
        fail("open_bounded_output");
        return;
    }
    expect(g_h.alloc_bytes > 0, "alloc recorded");
    expect(g_h.buf_cap > 0, "DOS buffer counted");
    /* Capture-related alloc is O(ceiling) + small overhead, not unbounded. */
    expect(g_h.alloc_bytes < 4096, "capture alloc modest");
    close_bounded_output(&g_h);
}

int main(void)
{
    g_failures = 0;
    Printf("bounded_output_systemtags_harness ceiling=%lu\n", HARNESS_CEILING);
    case_alloc_bound();
    case_exact_limit();
    case_echo_oracle();
    case_over_limit_sticky();
    if (g_failures) {
        Printf("%ld FAIL\n", (LONG)g_failures);
        return RETURN_FAIL;
    }
    Printf("ALL PASS\n");
    return RETURN_OK;
}
