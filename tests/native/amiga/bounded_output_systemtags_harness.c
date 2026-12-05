/*
 * R92/R93 standalone harness — uses reusable bounded_output_capture.h.
 * Not production amigentd. resource_safe_ready stays false.
 */
#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/memory.h>
#include <string.h>

#include "../../../src/native/amiga/daemon/bounded_output_capture.h"

#define CEILING 64UL
#define FLOOD_CHUNK 16UL
#define FLOOD_ROUNDS 8UL
#define ORACLE_CMD "C:Echo ATEST_ORACLE_OK"
#define ORACLE_OUT "ATEST_ORACLE_OK"
#define WRITER_CMD "bounded_flood_writer"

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
    UBYTE captured[160];
    BOOL shutdown_acked;
    BOOL close_ok;
    BOOL flush_ok;
    BOOL setup_ok;
    ULONG alloc_store;
    ULONG alloc_dos_buf;
    ULONG alloc_handler_stack;
    ULONG alloc_process_band;
    ULONG alloc_fh_band;
};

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
                           "writes=%ld ends=%ld flush=%ld cap=%lu close=%ld flushok=%ld "
                           "shut=%ld store=%lu dosbuf=%lu stack=%lu proc=%lu fh=%lu\n",
           (ULONG)m->name, m->rc, m->written, m->rejected, (LONG)m->tripped,
           m->write_pkts, m->end_pkts, m->flush_pkts, m->captured_len,
           (LONG)m->close_ok, (LONG)m->flush_ok, (LONG)m->shutdown_acked,
           m->alloc_store, m->alloc_dos_buf, m->alloc_handler_stack,
           m->alloc_process_band, m->alloc_fh_band);
}

static void fill_metrics_from_cap(struct case_metrics *m, struct amigent_bounded_capture *c)
{
    m->written = c->sink.written;
    m->rejected = c->rejected_bytes;
    m->tripped = c->sink.tripped;
    m->write_pkts = c->write_pkts;
    m->end_pkts = c->end_pkts;
    m->flush_pkts = c->flush_pkts;
    m->captured_len = c->store_len < sizeof(m->captured) ? c->store_len : sizeof(m->captured);
    if (m->captured_len)
        CopyMem(c->store, m->captured, m->captured_len);
    m->alloc_store = c->overhead_store;
    m->alloc_dos_buf = c->overhead_dos_buf;
    m->alloc_handler_stack = c->overhead_handler_stack;
    m->alloc_process_band = c->overhead_process_band;
    m->alloc_fh_band = c->overhead_fh_band;
}

static BOOL close_session(struct amigent_bounded_capture *c, struct case_metrics *m)
{
    /* Snapshot while store live, before close frees it. */
    if (m)
        fill_metrics_from_cap(m, c);
    if (!amigent_bounded_capture_close(c)) {
        if (m) {
            m->shutdown_acked = FALSE;
            m->close_ok = c->close_ok;
            m->flush_ok = c->flush_ok;
        }
        fail((CONST_STRPTR) "handler shutdown unacked; refusing unsafe free");
        return FALSE;
    }
    if (m) {
        m->shutdown_acked = TRUE;
        m->close_ok = c->close_ok;
        m->flush_ok = c->flush_ok;
    }
    return TRUE;
}

static void case_alloc_accounting(void)
{
    ULONG o = AMIGENT_BOUND_HANDLER_STACK + AMIGENT_BOUND_PROCESS_BAND +
              AMIGENT_BOUND_FH_BAND + 160UL + AMIGENT_BOUND_DEFAULT_DOS_BUF;

    Printf((CONST_STRPTR) "CASE alloc_accounting\n");
    Printf((CONST_STRPTR) "  store_cap=160 dos_buf=%lu handler_stack=%lu "
                          "process_band=%lu fh_band=%lu total_band=%lu\n",
           AMIGENT_BOUND_DEFAULT_DOS_BUF, AMIGENT_BOUND_HANDLER_STACK,
           AMIGENT_BOUND_PROCESS_BAND, AMIGENT_BOUND_FH_BAND, o);
    expect(AMIGENT_BOUND_HANDLER_STACK == 4096, (CONST_STRPTR) "handler stack 4096");
    expect(o < 8192, (CONST_STRPTR) "capture alloc band modest");
}

static void case_dos_exact_and_span(void)
{
    struct amigent_bounded_capture cap;
    struct case_metrics m;
    BPTR out;
    UBYTE block[40];
    LONG w;

    memset(&m, 0, sizeof m);
    m.name = "dos_exact_span";
    Printf((CONST_STRPTR) "CASE dos_exact_span\n");
    out = amigent_bounded_capture_open(&cap, 32, 32, FALSE);
    if (!out) {
        fail((CONST_STRPTR) "setup open_bound");
        return;
    }
    m.setup_ok = TRUE;
    memset(block, 'B', sizeof block);
    w = Write(out, block, 32);
    expect(w == 32, (CONST_STRPTR) "exact 32 Write accepted");
    w = Write(out, block, 1);
    expect(w < 0, (CONST_STRPTR) "one-past Write rejected");
    expect(IoErr() == ERROR_DISK_FULL, (CONST_STRPTR) "IoErr disk full");
    if (!close_session(&cap, &m))
        return;
    print_metrics(&m);

    memset(&m, 0, sizeof m);
    m.name = "dos_span";
    out = amigent_bounded_capture_open(&cap, 10, 10, FALSE);
    if (!out) {
        fail((CONST_STRPTR) "setup span");
        return;
    }
    w = Write(out, block, 6);
    expect(w == 6, (CONST_STRPTR) "prefix Write");
    w = Write(out, block, 5);
    expect(w < 0, (CONST_STRPTR) "spanning Write wholly rejected");
    expect(cap.sink.written == 6, (CONST_STRPTR) "no partial accept");
    close_session(&cap, &m);
    print_metrics(&m);
}

static void case_echo_oracle(void)
{
    struct amigent_bounded_capture cap;
    struct case_metrics m;
    BPTR out, nil;
    LONG rc;

    memset(&m, 0, sizeof m);
    m.name = "echo_oracle";
    Printf((CONST_STRPTR) "CASE echo_oracle\n");
    nil = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    if (!nil) {
        fail((CONST_STRPTR) "NIL: unavailable — aborting oracle case");
        return;
    }
    out = amigent_bounded_capture_open(&cap, CEILING, CEILING, FALSE);
    if (!out) {
        Close(nil);
        fail((CONST_STRPTR) "setup echo");
        return;
    }
    m.setup_ok = TRUE;
    /* External C:Echo — Shell-internal Echo does not hit custom SYS_Output. */
    rc = SystemTags((CONST_STRPTR)ORACLE_CMD,
                    SYS_Input, nil,
                    SYS_Output, out,
                    NP_CloseOutput, FALSE,
                    NP_Name, (ULONG) "h-echo",
                    NP_StackSize, 8192,
                    NP_WindowPtr, -1,
                    TAG_END);
    m.rc = rc;
    Close(nil);
    if (!close_session(&cap, &m))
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
    struct amigent_bounded_capture cap;
    struct case_metrics m;
    BPTR out, nil;
    LONG rc, sticky;

    memset(&m, 0, sizeof m);
    m.name = "systemtags_flood_writer";
    Printf((CONST_STRPTR) "CASE systemtags_flood_writer\n");
    nil = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    if (!nil) {
        fail((CONST_STRPTR) "NIL: unavailable — aborting flood case");
        return;
    }
    out = amigent_bounded_capture_open(&cap, CEILING, CEILING, FALSE);
    if (!out) {
        Close(nil);
        fail((CONST_STRPTR) "setup flood");
        return;
    }
    m.setup_ok = TRUE;
    rc = SystemTags((CONST_STRPTR)WRITER_CMD,
                    SYS_Input, nil,
                    SYS_Output, out,
                    NP_CloseOutput, FALSE,
                    NP_Name, (ULONG) "h-flood",
                    NP_StackSize, 8192,
                    NP_WindowPtr, -1,
                    TAG_END);
    m.rc = rc;
    sticky = Write(out, (APTR) "Z", 1);
    expect(sticky < 0, (CONST_STRPTR) "sticky Write fails after flood");
    expect(cap.sink.tripped, (CONST_STRPTR) "overflow sticky");
    Close(nil);
    if (!close_session(&cap, &m))
        return;
    expect(m.tripped, (CONST_STRPTR) "flood tripped ceiling");
    expect(m.written <= CEILING, (CONST_STRPTR) "written within ceiling");
    expect(m.captured_len <= CEILING, (CONST_STRPTR) "captured within ceiling");
    Printf((CONST_STRPTR) "  flood_writer rc=%ld (Write-fail != termination)\n", m.rc);
    print_metrics(&m);
}

static void case_buffered_flush(void)
{
    struct amigent_bounded_capture cap;
    struct case_metrics m;
    BPTR out;
    UBYTE block[20];
    LONG w;

    memset(&m, 0, sizeof m);
    m.name = "buffered_flush";
    Printf((CONST_STRPTR) "CASE buffered_flush\n");
    out = amigent_bounded_capture_open(&cap, 24, 24, TRUE);
    if (!out) {
        fail((CONST_STRPTR) "setup buffered");
        return;
    }
    m.setup_ok = TRUE;
    memset(block, 'C', sizeof block);
    w = Write(out, block, 20);
    expect(w == 20 || w > 0, (CONST_STRPTR) "buffered Write progressed");
    w = Write(out, block, 20);
    (void)w;
    if (!close_session(&cap, &m))
        return;
    expect(m.written <= 24, (CONST_STRPTR) "buffered path respects ceiling");
    /* flush_ok is actual Flush result, not inferred from !tripped */
    print_metrics(&m);
}

int main(void)
{
    struct Library *base;

    g_failures = 0;
    base = OpenLibrary((CONST_STRPTR) "dos.library", 0);
    if (!base)
        return RETURN_FAIL;
    DosBase = base;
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
