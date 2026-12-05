/*
 * Focused smoke: confined-style bounded capture + materialise (daemon runner shape).
 * Not a full amigentd TCP session. resource_safe_ready stays false.
 */
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>

#include "../../../src/native/amiga/daemon/bounded_output_capture.h"

#define CEILING 64UL
#define OUT_PATH "DH1:Harness/daemon-smoke-out"

static int fails;
struct Library *DosBase;

static void expect(BOOL ok, CONST_STRPTR msg)
{
    if (!ok) {
        Printf((CONST_STRPTR) "FAIL: %s\n", (ULONG)msg);
        fails++;
    }
}

static BOOL run_cmd(CONST_STRPTR cmd, ULONG ceiling, BOOL expect_trip, LONG *rc_out)
{
    struct amigent_bounded_capture cap;
    BPTR in, errfh, out, mf;
    LONG rc;

    in = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    errfh = Open((CONST_STRPTR) "NIL:", MODE_NEWFILE);
    if (!in || !errfh) {
        if (in) Close(in);
        if (errfh) Close(errfh);
        expect(FALSE, (CONST_STRPTR) "NIL: setup");
        return FALSE;
    }
    out = amigent_bounded_capture_open(&cap, ceiling, ceiling, FALSE);
    if (!out) {
        Close(in);
        Close(errfh);
        expect(FALSE, (CONST_STRPTR) "bound open");
        return FALSE;
    }
    rc = SystemTags(cmd, SYS_Input, in, SYS_Output, out, NP_CloseOutput, FALSE,
                    NP_Error, errfh, NP_CloseError, FALSE,
                    NP_Name, (ULONG) "d-smoke", NP_StackSize, 8192, NP_WindowPtr, -1,
                    TAG_END);
    if (rc_out)
        *rc_out = rc;
    expect(cap.sink.tripped == expect_trip, (CONST_STRPTR) "trip expectation");
    expect(cap.sink.written <= ceiling, (CONST_STRPTR) "written within ceiling");
    mf = Open((CONST_STRPTR)OUT_PATH, MODE_NEWFILE);
    expect(mf != (BPTR)0, (CONST_STRPTR) "materialise open");
    if (mf) {
        expect(amigent_bounded_capture_materialise(&cap, mf), (CONST_STRPTR) "materialise");
        Close(mf);
    }
    expect(amigent_bounded_capture_close(&cap), (CONST_STRPTR) "shutdown acked");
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
    Printf((CONST_STRPTR) "bounded_daemon_capture_smoke ceiling=%lu\n", CEILING);

    Printf((CONST_STRPTR) "CASE short C:Echo\n");
    run_cmd((CONST_STRPTR) "C:Echo ATEST_ORACLE_OK", CEILING, FALSE, &rc);
    expect(rc == 0, (CONST_STRPTR) "echo rc");

    Printf((CONST_STRPTR) "CASE flood writer\n");
    run_cmd((CONST_STRPTR) "bounded_flood_writer", CEILING, TRUE, &rc);
    Printf((CONST_STRPTR) "  flood rc=%ld (not equated to termination)\n", rc);

    CloseLibrary(base);
    if (fails) {
        Printf((CONST_STRPTR) "%ld FAIL\n", (LONG)fails);
        return RETURN_FAIL;
    }
    Printf((CONST_STRPTR) "ALL PASS\n");
    return RETURN_OK;
}
