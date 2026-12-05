/*
 * R94/R95/R96/R97 harness — reusable bounded_output_capture.h.
 * Capture state is AllocVec-owned (not stack). Finalize before materialise.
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
#define MAT_ROOT "RAM:atest-harness"
#define MAT_PATH "RAM:atest-harness/mat-out"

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
    ULONG mat_len;
    UBYTE mat[160];
    BOOL shutdown_acked;
    BOOL close_ok;
    BOOL flush_ok;
    BOOL capture_complete;
    BOOL materialise_ok;
    BOOL setup_ok;
    ULONG alloc_store;
    ULONG alloc_dos_buf;
    ULONG alloc_handler_stack;
    ULONG alloc_process_band;
    ULONG alloc_fh_band;
    ULONG budget;
};

static int g_failures;
static struct Library *DosBase;
/* Harness reservation owner token (stand-in for struct run *). */
static ULONG g_owner_token = 1;

static APTR harness_owner(void)
{
    return (APTR)&g_owner_token;
}

static BOOL harness_reserve(ULONG ceiling)
{
    ULONG budget = 0;

    return amigent_bound_reserve(ceiling, &budget, harness_owner());
}

static void harness_release(void)
{
    amigent_bound_release(harness_owner());
}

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
                           "writes=%ld ends=%ld flush=%ld cap=%lu mat=%lu "
                           "close=%ld flushok=%ld shut=%ld complete=%ld matok=%ld "
                           "store=%lu dosbuf=%lu stack=%lu proc=%lu fh=%lu budget=%lu\n",
           (ULONG)m->name, m->rc, m->written, m->rejected, (LONG)m->tripped,
           m->write_pkts, m->end_pkts, m->flush_pkts, m->captured_len, m->mat_len,
           (LONG)m->close_ok, (LONG)m->flush_ok, (LONG)m->shutdown_acked,
           (LONG)m->capture_complete, (LONG)m->materialise_ok,
           m->alloc_store, m->alloc_dos_buf, m->alloc_handler_stack,
           m->alloc_process_band, m->alloc_fh_band, m->budget);
}

static void fill_final_metrics(struct case_metrics *m, struct amigent_bounded_capture *c)
{
    /* R94: prefer authoritative post-flush finals. */
    m->written = c->final_written;
    m->rejected = c->final_rejected;
    m->tripped = c->final_tripped;
    m->write_pkts = c->write_pkts;
    m->end_pkts = c->end_pkts;
    m->flush_pkts = c->flush_pkts;
    m->captured_len = c->final_store_len < sizeof(m->captured)
                          ? c->final_store_len
                          : sizeof(m->captured);
    if (m->captured_len && c->store)
        CopyMem(c->store, m->captured, m->captured_len);
    m->shutdown_acked = c->shutdown_acked;
    m->close_ok = c->close_ok;
    m->flush_ok = c->flush_ok;
    m->capture_complete = c->capture_complete;
    m->materialise_ok = c->materialise_ok;
    m->alloc_store = c->overhead_store;
    m->alloc_dos_buf = c->overhead_dos_buf;
    m->alloc_handler_stack = c->overhead_handler_stack;
    m->alloc_process_band = c->overhead_process_band;
    m->alloc_fh_band = c->overhead_fh_band;
}

static BOOL read_mat_file(struct case_metrics *m)
{
    BPTR fh;
    LONG n;

    m->mat_len = 0;
    fh = Open((CONST_STRPTR)MAT_PATH, MODE_OLDFILE);
    if (!fh)
        return FALSE;
    n = Read(fh, m->mat, (LONG)sizeof(m->mat));
    Close(fh);
    if (n < 0)
        return FALSE;
    m->mat_len = (ULONG)n;
    return TRUE;
}

/*
 * finalize → optional materialise → release.
 * Capture struct itself is heap-owned; release does not FreeVec it.
 */
static BOOL finalize_session(struct amigent_bounded_capture *c, struct case_metrics *m,
                             BOOL do_materialise)
{
    if (!amigent_bounded_capture_finalize(c)) {
        if (m) {
            fill_final_metrics(m, c);
            m->shutdown_acked = FALSE;
            m->capture_complete = FALSE;
        }
        fail((CONST_STRPTR) "finalize/shutdown unacked; retaining capture state");
        return FALSE;
    }
    if (m)
        fill_final_metrics(m, c);
    if (do_materialise) {
        BPTR root;
        if (!(root = Lock((CONST_STRPTR)MAT_ROOT, SHARED_LOCK))) {
            root = CreateDir((CONST_STRPTR)MAT_ROOT);
            if (root)
                UnLock(root);
        } else {
            UnLock(root);
        }
        BPTR mf = Open((CONST_STRPTR)MAT_PATH, MODE_NEWFILE);
        if (!mf) {
            fail((CONST_STRPTR) "materialise open");
            amigent_bounded_capture_release(c);
            return FALSE;
        }
        if (!amigent_bounded_capture_materialise(c, mf)) {
            Close(mf);
            if (m)
                m->materialise_ok = FALSE;
            fail((CONST_STRPTR) "materialise write");
            amigent_bounded_capture_release(c);
            return FALSE;
        }
        Close(mf);
        if (m) {
            m->materialise_ok = TRUE;
            expect(read_mat_file(m), (CONST_STRPTR) "read materialised file");
            expect(m->mat_len == m->captured_len, (CONST_STRPTR) "mat len == final store");
            if (m->mat_len)
                expect(memcmp(m->mat, m->captured, m->mat_len) == 0,
                       (CONST_STRPTR) "exact materialised bytes");
        }
    }
    amigent_bounded_capture_release(c);
    harness_release();
    return TRUE;
}

static struct amigent_bounded_capture *alloc_cap(void)
{
    return (struct amigent_bounded_capture *)AllocVec(
        sizeof(struct amigent_bounded_capture), MEMF_PUBLIC | MEMF_CLEAR);
}

static void free_cap(struct amigent_bounded_capture *c)
{
    harness_release();
    if (c && !c->uncertain)
        FreeVec(c);
    /* Uncertain: retain full capture state (R95/R96). */
}

static void case_alloc_accounting(void)
{
    ULONG budget;
    ULONG echo_reserve;

    Printf((CONST_STRPTR) "CASE alloc_accounting\n");
    expect(amigent_bound_resources_ok(CEILING, &budget), (CONST_STRPTR) "admit ceiling");
    expect(!amigent_bound_resources_ok(0, NULL), (CONST_STRPTR) "refuse zero ceiling");
    echo_reserve = amigent_bound_echo_reserve();
    Printf((CONST_STRPTR) "  ceiling=%lu budget=%lu echo_reserve=%lu "
                          "handler_stack=%lu runner_stack=%lu cmd_stack=%lu\n",
           CEILING, budget, echo_reserve, AMIGENT_BOUND_HANDLER_STACK,
           AMIGENT_BOUND_RUNNER_STACK, AMIGENT_BOUND_CMD_STACK);
    expect(AMIGENT_BOUND_HANDLER_STACK == 4096, (CONST_STRPTR) "handler stack 4096");
    expect(budget == amigent_bound_budget_bytes(CEILING), (CONST_STRPTR) "budget formula");
    expect(echo_reserve > amigent_bound_budget_bytes(AMIGENT_BOUND_ECHO_CAPTURE),
           (CONST_STRPTR) "echo reserve includes margin");
    /* Simultaneous: 2*ceiling store+scratch + stacks + bands + protocol. */
    expect(budget >= (CEILING + CEILING + AMIGENT_BOUND_HANDLER_STACK +
                      AMIGENT_BOUND_RUNNER_STACK + AMIGENT_BOUND_CMD_STACK),
           (CONST_STRPTR) "budget covers twin capture + stacks");
}

static void case_dos_exact_and_span(void)
{
    struct amigent_bounded_capture *cap;
    struct case_metrics m;
    BPTR out;
    UBYTE block[40];
    LONG w;

    memset(&m, 0, sizeof m);
    m.name = "dos_exact_span";
    Printf((CONST_STRPTR) "CASE dos_exact_span\n");
    cap = alloc_cap();
    if (!cap) {
        fail((CONST_STRPTR) "AllocVec capture");
        return;
    }
    if (!harness_reserve(32)) {

        fail((CONST_STRPTR) "reserve");

        free_cap(cap);

        return;

    }

    out = amigent_bounded_capture_open(cap, 32, 32, FALSE, harness_owner());
    if (!out) {
        fail((CONST_STRPTR) "setup open_bound");
        free_cap(cap);
        return;
    }
    m.setup_ok = TRUE;
    memset(block, 'B', sizeof block);
    w = Write(out, block, 32);
    expect(w == 32, (CONST_STRPTR) "exact 32 Write accepted");
    w = Write(out, block, 1);
    expect(w < 0, (CONST_STRPTR) "one-past Write rejected");
    expect(IoErr() == ERROR_DISK_FULL, (CONST_STRPTR) "IoErr disk full");
    if (!finalize_session(cap, &m, TRUE)) {
        free_cap(cap);
        return;
    }
    expect(m.written == 32, (CONST_STRPTR) "final_written==32");
    expect(m.tripped, (CONST_STRPTR) "final_tripped after one-past");
    expect(m.capture_complete, (CONST_STRPTR) "capture_complete");
    print_metrics(&m);
    free_cap(cap);

    memset(&m, 0, sizeof m);
    m.name = "dos_span";
    cap = alloc_cap();
    if (!cap) {
        fail((CONST_STRPTR) "AllocVec span");
        return;
    }
    if (!harness_reserve(10)) {

        fail((CONST_STRPTR) "reserve");

        free_cap(cap);

        return;

    }

    out = amigent_bounded_capture_open(cap, 10, 10, FALSE, harness_owner());
    if (!out) {
        fail((CONST_STRPTR) "setup span");
        free_cap(cap);
        return;
    }
    w = Write(out, block, 6);
    expect(w == 6, (CONST_STRPTR) "prefix Write");
    w = Write(out, block, 5);
    expect(w < 0, (CONST_STRPTR) "spanning Write wholly rejected");
    expect(cap->sink.written == 6, (CONST_STRPTR) "no partial accept");
    finalize_session(cap, &m, TRUE);
    expect(m.written == 6, (CONST_STRPTR) "final_written==6");
    print_metrics(&m);
    free_cap(cap);
}

static void case_echo_oracle(void)
{
    struct amigent_bounded_capture *cap;
    struct case_metrics m;
    BPTR out, nil;
    LONG rc;
    ULONG budget = 0;

    memset(&m, 0, sizeof m);
    m.name = "echo_oracle";
    Printf((CONST_STRPTR) "CASE echo_oracle\n");
    expect(amigent_bound_resources_ok(CEILING, &budget), (CONST_STRPTR) "echo admit");
    m.budget = budget;
    nil = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    if (!nil) {
        fail((CONST_STRPTR) "NIL: unavailable — aborting oracle case");
        return;
    }
    cap = alloc_cap();
    if (!cap) {
        Close(nil);
        fail((CONST_STRPTR) "AllocVec echo");
        return;
    }
    if (!harness_reserve(CEILING)) {

        fail((CONST_STRPTR) "reserve");

        free_cap(cap);

        return;

    }

    out = amigent_bounded_capture_open(cap, CEILING, CEILING, FALSE, harness_owner());
    if (!out) {
        Close(nil);
        free_cap(cap);
        fail((CONST_STRPTR) "setup echo");
        return;
    }
    m.setup_ok = TRUE;
    /* External C:Echo — Shell-internal Echo does not hit custom SYS_Output.
     * Error stream opened separately; NP_Error tags are not assumed filtered. */
    {
        BPTR errfh = Open((CONST_STRPTR) "NIL:", MODE_NEWFILE);
        expect(errfh != (BPTR)0, (CONST_STRPTR) "err NIL: open (actual semantics)");
        if (errfh)
            cap->err_stream_ok = TRUE;
        rc = SystemTags((CONST_STRPTR)ORACLE_CMD,
                        SYS_Input, nil,
                        SYS_Output, out,
                        NP_CloseOutput, FALSE,
                        NP_Error, errfh, NP_CloseError, FALSE,
                        NP_Name, (ULONG) "h-echo",
                        NP_StackSize, AMIGENT_BOUND_CMD_STACK,
                        NP_WindowPtr, -1,
                        TAG_END);
        if (errfh)
            Close(errfh);
    }
    m.rc = rc;
    Close(nil);
    if (!finalize_session(cap, &m, TRUE)) {
        free_cap(cap);
        return;
    }
    expect(m.rc == 0, (CONST_STRPTR) "Echo rc==0");
    expect(!m.tripped, (CONST_STRPTR) "Echo no overflow (final)");
    expect(m.write_pkts > 0 || m.captured_len > 0, (CONST_STRPTR) "writes reached sink");
    expect(stdout_equals_oracle(m.captured, m.captured_len),
           (CONST_STRPTR) "exact Echo stdout final");
    expect(stdout_equals_oracle(m.mat, m.mat_len),
           (CONST_STRPTR) "exact Echo materialised");
    expect(m.capture_complete && m.materialise_ok, (CONST_STRPTR) "complete+mat ok");
    print_metrics(&m);
    free_cap(cap);
}

static void case_systemtags_flood_writer(void)
{
    struct amigent_bounded_capture *cap;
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
    cap = alloc_cap();
    if (!cap) {
        Close(nil);
        fail((CONST_STRPTR) "AllocVec flood");
        return;
    }
    if (!harness_reserve(CEILING)) {

        fail((CONST_STRPTR) "reserve");

        free_cap(cap);

        return;

    }

    out = amigent_bounded_capture_open(cap, CEILING, CEILING, FALSE, harness_owner());
    if (!out) {
        Close(nil);
        free_cap(cap);
        fail((CONST_STRPTR) "setup flood");
        return;
    }
    m.setup_ok = TRUE;
    rc = SystemTags((CONST_STRPTR)WRITER_CMD,
                    SYS_Input, nil,
                    SYS_Output, out,
                    NP_CloseOutput, FALSE,
                    NP_Name, (ULONG) "h-flood",
                    NP_StackSize, AMIGENT_BOUND_CMD_STACK,
                    NP_WindowPtr, -1,
                    TAG_END);
    m.rc = rc;
    sticky = Write(out, (APTR) "Z", 1);
    expect(sticky < 0, (CONST_STRPTR) "sticky Write fails after flood");
    expect(cap->sink.tripped, (CONST_STRPTR) "overflow sticky live");
    Close(nil);
    if (!finalize_session(cap, &m, TRUE)) {
        free_cap(cap);
        return;
    }
    expect(m.tripped, (CONST_STRPTR) "flood final_tripped");
    expect(m.written <= CEILING, (CONST_STRPTR) "final_written within ceiling");
    expect(m.captured_len <= CEILING, (CONST_STRPTR) "final store within ceiling");
    expect(m.mat_len == m.captured_len, (CONST_STRPTR) "flood mat==final");
    /* Sticky overflow independent of command rc. */
    Printf((CONST_STRPTR) "  flood_writer rc=%ld tripped=%ld (rc independent)\n",
           m.rc, (LONG)m.tripped);
    print_metrics(&m);
    free_cap(cap);
}

static void case_buffered_flush(void)
{
    struct amigent_bounded_capture *cap;
    struct case_metrics m;
    BPTR out;
    UBYTE block[20];
    LONG w;

    memset(&m, 0, sizeof m);
    m.name = "buffered_flush";
    Printf((CONST_STRPTR) "CASE buffered_flush\n");
    cap = alloc_cap();
    if (!cap) {
        fail((CONST_STRPTR) "AllocVec buffered");
        return;
    }
    if (!harness_reserve(24)) {

        fail((CONST_STRPTR) "reserve");

        free_cap(cap);

        return;

    }

    out = amigent_bounded_capture_open(cap, 24, 24, TRUE, harness_owner());
    if (!out) {
        fail((CONST_STRPTR) "setup buffered");
        free_cap(cap);
        return;
    }
    m.setup_ok = TRUE;
    memset(block, 'C', sizeof block);
    w = Write(out, block, 20);
    expect(w == 20 || w > 0, (CONST_STRPTR) "buffered Write progressed");
    w = Write(out, block, 20);
    (void)w;
    if (!finalize_session(cap, &m, TRUE)) {
        free_cap(cap);
        return;
    }
    expect(m.written <= 24, (CONST_STRPTR) "buffered final respects ceiling");
    expect(m.flush_ok || m.tripped, (CONST_STRPTR) "flush recorded honestly");
    print_metrics(&m);
    free_cap(cap);
}


static void case_finalize_requires_handover_metrics(void)
{
    struct amigent_bounded_capture *cap;
    struct case_metrics m;
    BPTR out;
    UBYTE block[8];
    LONG w;

    memset(&m, 0, sizeof m);
    m.name = "finalize_metrics_after_handover";
    Printf((CONST_STRPTR) "CASE finalize_metrics_after_handover\n");
    cap = alloc_cap();
    if (!cap) {
        fail((CONST_STRPTR) "AllocVec");
        return;
    }
    if (!harness_reserve(16)) {

        fail((CONST_STRPTR) "reserve");

        free_cap(cap);

        return;

    }

    out = amigent_bounded_capture_open(cap, 16, 16, FALSE, harness_owner());
    if (!out) {
        fail((CONST_STRPTR) "open");
        free_cap(cap);
        return;
    }
    memset(block, 'A', sizeof block);
    w = Write(out, block, 8);
    expect(w == 8, (CONST_STRPTR) "write 8");
    /* Before finalize, final_* must not yet be authoritative latch. */
    expect(cap->final_store_len == 0, (CONST_STRPTR) "final_store_len unset pre-finalize");
    if (!finalize_session(cap, &m, TRUE)) {
        free_cap(cap);
        return;
    }
    expect(m.capture_complete, (CONST_STRPTR) "complete after handover");
    expect(m.written == 8, (CONST_STRPTR) "final_written after handover");
    expect(m.captured_len == 8, (CONST_STRPTR) "final_store_len after handover");
    expect(m.mat_len == 8, (CONST_STRPTR) "materialised exact length");
    print_metrics(&m);
    free_cap(cap);
}


static void case_unexpected_close_fails_closed(void)
{
    struct amigent_bounded_capture *cap;
    BPTR out;
    UBYTE block[4];
    LONG w;

    Printf((CONST_STRPTR) "CASE unexpected_close_fails_closed\n");
    cap = alloc_cap();
    if (!cap) {
        fail((CONST_STRPTR) "AllocVec");
        return;
    }
    if (!harness_reserve(16)) {

        fail((CONST_STRPTR) "reserve");

        free_cap(cap);

        return;

    }

    out = amigent_bounded_capture_open(cap, 16, 16, FALSE, harness_owner());
    if (!out) {
        fail((CONST_STRPTR) "open");
        free_cap(cap);
        return;
    }
    memset(block, 'B', sizeof block);
    w = Write(out, block, 4);
    expect(w == 4, (CONST_STRPTR) "write 4");
    /*
     * Failure injection: Close the real FH, then leave fh_live set with a null
     * BPTR so finalize takes the unexpected I/O path (not overflow). Handler
     * shutdown must still complete without lifetime uncertainty.
     */
    Close(out);
    cap->fh = (BPTR)0;
    cap->fh_live = TRUE;
    expect(!amigent_bounded_capture_finalize(cap), (CONST_STRPTR) "finalize fails closed");
    expect(cap->unexpected_io_fail, (CONST_STRPTR) "unexpected_io_fail latched");
    expect(!cap->overflow_flush, (CONST_STRPTR) "not overflow_flush");
    expect(!cap->uncertain, (CONST_STRPTR) "not lifetime uncertain");
    expect(!cap->capture_complete, (CONST_STRPTR) "not capture_complete");
    expect(cap->dead, (CONST_STRPTR) "handler dead after handover");
    amigent_bounded_capture_release(cap);
    free_cap(cap);
}

static void case_materialise_null_fails(void)
{
    struct amigent_bounded_capture *cap;
    BPTR out;
    UBYTE block[4];
    LONG w;

    Printf((CONST_STRPTR) "CASE materialise_null_fails\n");
    cap = alloc_cap();
    if (!cap) {
        fail((CONST_STRPTR) "AllocVec");
        return;
    }
    if (!harness_reserve(16)) {

        fail((CONST_STRPTR) "reserve");

        free_cap(cap);

        return;

    }

    out = amigent_bounded_capture_open(cap, 16, 16, FALSE, harness_owner());
    if (!out) {
        fail((CONST_STRPTR) "open");
        free_cap(cap);
        return;
    }
    memset(block, 'C', sizeof block);
    w = Write(out, block, 4);
    expect(w == 4, (CONST_STRPTR) "write 4");
    if (!amigent_bounded_capture_finalize(cap)) {
        fail((CONST_STRPTR) "finalize");
        free_cap(cap);
        return;
    }
    expect(cap->capture_complete, (CONST_STRPTR) "complete before materialise");
    expect(!amigent_bounded_capture_materialise(cap, (BPTR)0),
           (CONST_STRPTR) "null materialise fails");
    expect(!cap->materialise_ok, (CONST_STRPTR) "materialise_ok false");
    amigent_bounded_capture_release(cap);
    free_cap(cap);
}


static void case_exclusive_and_uncertain_admit(void)
{
    ULONG budget = 0;
    static ULONG owner_a = 0xA;
    static ULONG owner_b = 0xB;

    Printf((CONST_STRPTR) "CASE exclusive_and_uncertain_admit\n");
    expect(amigent_bound_can_admit_new(), (CONST_STRPTR) "slot free initially");
    expect(amigent_bound_reserve(32, &budget, (APTR)&owner_a),
           (CONST_STRPTR) "owner A reserves");
    expect(!amigent_bound_can_admit_new(), (CONST_STRPTR) "slot busy after reserve");
    expect(!amigent_bound_reserve(32, &budget, (APTR)&owner_b),
           (CONST_STRPTR) "owner B competing reserve refused");
    expect(amigent_bound_owned_ok(32, &budget, (APTR)&owner_a),
           (CONST_STRPTR) "owner A owned_ok proceeds");
    expect(!amigent_bound_owned_ok(32, &budget, (APTR)&owner_b),
           (CONST_STRPTR) "owner B owned_ok refused");
    amigent_bound_release((APTR)&owner_a);
    expect(amigent_bound_can_admit_new(), (CONST_STRPTR) "slot free after release");
    expect(amigent_bound_reserve(32, &budget, (APTR)&owner_b),
           (CONST_STRPTR) "owner B reserves after release");
    amigent_bound_release((APTR)&owner_b);

    expect(amigent_bound_reserve(32, &budget, (APTR)&owner_a),
           (CONST_STRPTR) "A reserves for uncertain gate");
    amigent_bound_uncertain_live = 1;
    expect(!amigent_bound_owned_ok(32, &budget, (APTR)&owner_a),
           (CONST_STRPTR) "owned_ok blocked while uncertain");
    expect(!amigent_bound_reserve(32, &budget, (APTR)&owner_b),
           (CONST_STRPTR) "new reserve blocked while uncertain");
    amigent_bound_uncertain_live = 0;
    amigent_bound_release((APTR)&owner_a);
    expect(amigent_bound_can_admit_new(), (CONST_STRPTR) "slot free after uncertain clear");
}


static void case_admit_ceiling_bounds(void)
{
    ULONG budget = 0;

    Printf((CONST_STRPTR) "CASE admit_ceiling_bounds\n");
    expect(!amigent_bound_ceiling_ok(0), (CONST_STRPTR) "refuse zero");
    expect(amigent_bound_ceiling_ok(AMIGENT_BOUND_CEILING_MAX), (CONST_STRPTR) "max ok");
    expect(!amigent_bound_ceiling_ok(AMIGENT_BOUND_CEILING_MAX + 1),
           (CONST_STRPTR) "refuse max+1");
    expect(amigent_bound_budget_bytes_safe(32, &budget), (CONST_STRPTR) "budget safe 32");
    expect(!amigent_bound_budget_bytes_safe(0xFFFFFFFFUL, &budget),
           (CONST_STRPTR) "refuse wrap");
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

    Printf((CONST_STRPTR) "bounded_output_systemtags_harness R94/R95/R96 ceiling=%lu\n",
           CEILING);
    Printf((CONST_STRPTR) "dos.library version=%ld revision=%ld\n",
           (LONG)DosBase->lib_Version, (LONG)DosBase->lib_Revision);

    case_alloc_accounting();
    case_admit_ceiling_bounds();
    case_exclusive_and_uncertain_admit();
    case_finalize_requires_handover_metrics();
    case_unexpected_close_fails_closed();
    case_materialise_null_fails();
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
