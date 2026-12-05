/*
 * Daemon-shaped smoke: finalize → materialise → release (runner_main order).
 * Heap-owned capture. Not a full amigentd TCP session.
 * resource_safe_ready stays false. Bounded capture != arbitrary-command safety.
 */
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>

#include "../../../src/native/amiga/daemon/bounded_output_capture.h"

#define CEILING 64UL
#define OUT_ROOT "RAM:atest-harness"
#define OUT_PATH "RAM:atest-harness/daemon-smoke-out"
#define ORACLE_OUT "ATEST_ORACLE_OK"

static int fails;
struct Library *DosBase;

static void expect(BOOL ok, CONST_STRPTR msg)
{
    if (!ok) {
        Printf((CONST_STRPTR) "FAIL: %s\n", (ULONG)msg);
        fails++;
    }
}

static BOOL oracle_match(const UBYTE *p, ULONG n)
{
    const char *want = ORACLE_OUT;
    ULONG wlen = strlen(want);

    if (n >= 2 && p[n - 2] == '\r' && p[n - 1] == '\n')
        n -= 2;
    else if (n >= 1 && (p[n - 1] == '\n' || p[n - 1] == '\r'))
        n -= 1;
    return n == wlen && memcmp(p, want, wlen) == 0;
}

static BOOL run_cmd(CONST_STRPTR cmd, ULONG ceiling, BOOL expect_trip, LONG *rc_out,
                    BOOL check_oracle)
{
    struct amigent_bounded_capture *cap;
    BPTR in, errfh, out, mf;
    LONG rc;
    ULONG budget = 0;
    UBYTE buf[160];
    LONG n;

    cap = (struct amigent_bounded_capture *)AllocVec(
        sizeof(*cap), MEMF_PUBLIC | MEMF_CLEAR);
    if (!cap) {
        expect(FALSE, (CONST_STRPTR) "AllocVec capture");
        return FALSE;
    }
    expect(amigent_bound_reserve(ceiling, &budget, (APTR)cap),
           (CONST_STRPTR) "reserve");
    Printf((CONST_STRPTR) "  budget=%lu\n", budget);

    in = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    errfh = Open((CONST_STRPTR) "NIL:", MODE_NEWFILE);
    if (!in || !errfh) {
        if (in) Close(in);
        if (errfh) Close(errfh);
        amigent_bound_release((APTR)cap);
        FreeVec(cap);
        expect(FALSE, (CONST_STRPTR) "NIL: setup (err stream actual open)");
        return FALSE;
    }
    cap->err_stream_ok = TRUE;
    out = amigent_bounded_capture_open(cap, ceiling, ceiling, FALSE, (APTR)cap);
    if (!out) {
        Close(in);
        Close(errfh);
        if (cap->uncertain) {
            expect(FALSE, (CONST_STRPTR) "bound open uncertain — retaining");
            return FALSE; /* retain cap */
        }
        amigent_bound_release((APTR)cap);
        FreeVec(cap);
        expect(FALSE, (CONST_STRPTR) "bound open");
        return FALSE;
    }
    rc = SystemTags(cmd, SYS_Input, in, SYS_Output, out, NP_CloseOutput, FALSE,
                    NP_Error, errfh, NP_CloseError, FALSE,
                    NP_Name, (ULONG) "d-smoke",
                    NP_StackSize, AMIGENT_BOUND_CMD_STACK, NP_WindowPtr, -1,
                    TAG_END);
    if (rc_out)
        *rc_out = rc;

    /* R94: finalize BEFORE materialise; sticky trip from final_* */
    expect(amigent_bounded_capture_finalize(cap), (CONST_STRPTR) "finalize/shutdown");
    expect(cap->capture_complete, (CONST_STRPTR) "capture_complete");
    expect(cap->final_tripped == expect_trip, (CONST_STRPTR) "final trip expectation");
    expect(cap->final_written <= ceiling, (CONST_STRPTR) "final_written within ceiling");

    {
        BPTR root;
        if (!(root = Lock((CONST_STRPTR)OUT_ROOT, SHARED_LOCK))) {
            root = CreateDir((CONST_STRPTR)OUT_ROOT);
            if (root)
                UnLock(root);
        } else {
            UnLock(root);
        }
    }
    mf = Open((CONST_STRPTR)OUT_PATH, MODE_NEWFILE);
    expect(mf != (BPTR)0, (CONST_STRPTR) "materialise open");
    if (mf) {
        expect(amigent_bounded_capture_materialise(cap, mf), (CONST_STRPTR) "materialise");
        Close(mf);
    }
    expect(cap->materialise_ok, (CONST_STRPTR) "materialise_ok");

    if (check_oracle) {
        mf = Open((CONST_STRPTR)OUT_PATH, MODE_OLDFILE);
        expect(mf != (BPTR)0, (CONST_STRPTR) "reread mat");
        if (mf) {
            n = Read(mf, buf, (LONG)sizeof(buf));
            Close(mf);
            expect(n >= 0 && oracle_match(buf, (ULONG)n),
                   (CONST_STRPTR) "exact materialised oracle");
            expect((ULONG)n == cap->final_store_len ||
                       (n > 0 && (ULONG)n == cap->final_store_len),
                   (CONST_STRPTR) "mat size == final_store_len");
        }
    }

    amigent_bounded_capture_release(cap);
    amigent_bound_release((APTR)cap);
    FreeVec(cap);
    Close(in);
    Close(errfh);
    return TRUE;
}

int main(void)
{
    LONG rc = -1;
    struct Library *base = OpenLibrary((CONST_STRPTR) "dos.library", 0);

    if (!base)
        return RETURN_FAIL;
    DosBase = base;
    ((struct Process *)FindTask(NULL))->pr_WindowPtr = (APTR)-1L;
    fails = 0;
    Printf((CONST_STRPTR) "bounded_daemon_capture_smoke R94/R95/R96 ceiling=%lu\n",
           CEILING);

    Printf((CONST_STRPTR) "CASE short C:Echo\n");
    run_cmd((CONST_STRPTR) "C:Echo ATEST_ORACLE_OK", CEILING, FALSE, &rc, TRUE);
    expect(rc == 0, (CONST_STRPTR) "echo rc");

    Printf((CONST_STRPTR) "CASE flood writer\n");
    run_cmd((CONST_STRPTR) "bounded_flood_writer", CEILING, TRUE, &rc, FALSE);
    Printf((CONST_STRPTR) "  flood rc=%ld (not equated to termination; trip sticky)\n",
           rc);

    CloseLibrary(base);
    if (fails) {
        Printf((CONST_STRPTR) "%ld FAIL\n", (LONG)fails);
        return RETURN_FAIL;
    }
    Printf((CONST_STRPTR) "ALL PASS\n");
    return RETURN_OK;
}
