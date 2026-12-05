/*
 * Physical-specific ApolloOS/standalone bounded-capture harness.
 * NOT production amigentd. NOT AmiGent EXEC. resource_safe_ready stays false.
 *
 * Authorised namespace (exact): RAM:atest-apollo-standalone/
 * Finite cases, fail-fast, owned-only cleanup. Echo ceiling 32. Flood via
 * absolute staged path under the namespace.
 *
 * Operator-attested RAM: pass ATTEST_RAM on the command line (session-only).
 * Does NOT create S:amigent.ram-volatile or any persistent marker.
 */
#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/memory.h>
#include <string.h>

#include "../../../src/native/amiga/daemon/bounded_output_capture.h"

#define NS_ROOT        "RAM:atest-apollo-standalone"
#define NS_MAT         "RAM:atest-apollo-standalone/mat-out"
#define NS_WRITER      "RAM:atest-apollo-standalone/bounded_flood_writer"
#define NS_HARNESS_OUT "RAM:atest-apollo-standalone/harness-log.txt"
#define ECHO_CEILING   32UL
#define FLOOD_CEILING  64UL
#define ORACLE_CMD     "C:Echo ATEST_ORACLE_OK"
#define ORACLE_OUT     "ATEST_ORACLE_OK"
#define WRITER_STAGE_DEFAULT "C:bounded_flood_writer"

static struct Library *DosBase;
static int g_fail;
static int g_halt; /* fail-fast / uncertainty */
static int g_owned_ns;
static int g_owned_mat;
static int g_owned_writer;
static int g_attest_ram;
static int g_expect_collision;
static ULONG g_owner_tok = 1;
static char g_writer_stage[108];

static void say(CONST_STRPTR s)
{
    Printf((CONST_STRPTR) "%s\n", (ULONG)s);
}

static void fail_stop(CONST_STRPTR msg)
{
    Printf((CONST_STRPTR) "FAIL-STOP: %s\n", (ULONG)msg);
    g_fail++;
    g_halt = 1;
}

static void expect(BOOL ok, CONST_STRPTR msg)
{
    if (!ok)
        fail_stop(msg);
}

static APTR owner(void)
{
    return (APTR)&g_owner_tok;
}

static BOOL reserve_ceil(ULONG ceiling)
{
    ULONG budget = 0;
    return amigent_bound_reserve(ceiling, &budget, owner());
}

static void release_res(void)
{
    amigent_bound_release(owner());
}

/* Non-mutating Handler BSTR identity, or session ATTEST_RAM (no S: write). */
static BOOL ram_ok(void)
{
    struct DosList *dl;
    BOOL handler_ok = FALSE;
    BOOL cleared = FALSE;
    UBYTE *handler;
    char buf[80];
    int n, i;

    dl = LockDosList(LDF_DEVICES | LDF_READ);
    while ((dl = NextDosEntry(dl, LDF_DEVICES))) {
        UBYTE *name = BADDR(dl->dol_Name);
        if (!name || name[0] != 3)
            continue;
        if (!((name[1] == 'R' || name[1] == 'r') && (name[2] == 'A' || name[2] == 'a') &&
              (name[3] == 'M' || name[3] == 'm')))
            continue;
        handler = BADDR(dl->dol_misc.dol_handler.dol_Handler);
        if (!handler || handler[0] == 0) {
            cleared = TRUE;
            break;
        }
        if (handler[0] >= sizeof(buf))
            break;
        n = handler[0];
        for (i = 0; i < n; i++) {
            char c = (char)handler[i + 1];
            buf[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        }
        buf[n] = 0;
        {
            int has_ram = 0, has_handler = 0, j;
            for (j = 0; buf[j]; j++) {
                if (buf[j] == 'r' && buf[j + 1] == 'a' && buf[j + 2] == 'm')
                    has_ram = 1;
                if (buf[j] == 'h' && buf[j + 1] == 'a' && buf[j + 2] == 'n' &&
                    buf[j + 3] == 'd' && buf[j + 4] == 'l' && buf[j + 5] == 'e' &&
                    buf[j + 6] == 'r')
                    has_handler = 1;
            }
            if (has_ram && has_handler)
                handler_ok = TRUE;
        }
        break;
    }
    UnLockDosList(LDF_DEVICES | LDF_READ);
    if (handler_ok)
        return TRUE;
    if (cleared && g_attest_ram) {
        say((CONST_STRPTR) "RAM: cleared Handler path; ATTEST_RAM session attestation accepted");
        return TRUE;
    }
    return FALSE;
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

static BOOL echo_available(void)
{
    BPTR lk = Lock((CONST_STRPTR) "C:Echo", SHARED_LOCK);
    if (!lk)
        return FALSE;
    UnLock(lk);
    return TRUE;
}

/* Exclusive namespace: refuse collision; CreateDir must succeed. */
static BOOL claim_namespace(void)
{
    BPTR lk, created;

    lk = Lock((CONST_STRPTR)NS_ROOT, SHARED_LOCK);
    if (lk) {
        UnLock(lk);
        fail_stop((CONST_STRPTR) "staging namespace collision (exists)");
        return FALSE;
    }
    created = CreateDir((CONST_STRPTR)NS_ROOT);
    if (!created) {
        fail_stop((CONST_STRPTR) "CreateDir namespace failed");
        return FALSE;
    }
    UnLock(created);
    g_owned_ns = 1;
    say((CONST_STRPTR) "owned namespace " NS_ROOT);
    return TRUE;
}

static void owned_cleanup(void)
{
    if (g_owned_mat) {
        DeleteFile((CONST_STRPTR)NS_MAT);
        g_owned_mat = 0;
    }
    if (g_owned_writer) {
        DeleteFile((CONST_STRPTR)NS_WRITER);
        g_owned_writer = 0;
    }
    if (g_owned_ns) {
        DeleteFile((CONST_STRPTR)NS_ROOT); /* may fail if not empty — try children first */
        /* directory delete: Amiga DeleteFile on empty dir */
        DeleteFile((CONST_STRPTR)NS_ROOT);
        g_owned_ns = 0;
    }
}

static BOOL stage_writer(void)
{
    BPTR from, to;
    UBYTE buf[512];
    LONG n;

    from = Open((CONST_STRPTR)g_writer_stage, MODE_OLDFILE);
    if (!from) {
        fail_stop((CONST_STRPTR) "writer stage source missing");
        return FALSE;
    }
    to = Open((CONST_STRPTR)NS_WRITER, MODE_NEWFILE);
    if (!to) {
        Close(from);
        fail_stop((CONST_STRPTR) "writer stage dest open failed");
        return FALSE;
    }
    while ((n = Read(from, buf, (LONG)sizeof(buf))) > 0) {
        if (Write(to, buf, n) != n) {
            Close(from);
            Close(to);
            fail_stop((CONST_STRPTR) "writer stage copy failed");
            return FALSE;
        }
    }
    Close(from);
    if (!Close(to)) {
        fail_stop((CONST_STRPTR) "writer stage Close failed");
        return FALSE;
    }
    g_owned_writer = 1;
    Printf((CONST_STRPTR) "staged writer absolute path %s\n", (ULONG)NS_WRITER);
    return TRUE;
}

static struct amigent_bounded_capture *alloc_cap(void)
{
    return (struct amigent_bounded_capture *)AllocVec(
        sizeof(struct amigent_bounded_capture), MEMF_PUBLIC | MEMF_CLEAR);
}

/*
 * On uncertainty: retain capture; do NOT FreeSignal/FreeVec. Halt.
 * Safe operator recovery: reboot / power-cycle — never manually free a live
 * uncertain handler's resources.
 */
static void retain_uncertain(struct amigent_bounded_capture *c, CONST_STRPTR why)
{
    Printf((CONST_STRPTR) "UNCERTAIN-HALT: %s — retain capture; no FreeSignal/FreeVec\n",
           (ULONG)why);
    g_halt = 1;
    g_fail++;
    (void)c;
    release_res(); /* drop exclusive admit so operator reboot is the recovery */
}

static BOOL materialise_checked(struct amigent_bounded_capture *c)
{
    BPTR mf;
    BOOL close_ok;
    UBYTE buf[160];
    LONG n;

    mf = Open((CONST_STRPTR)NS_MAT, MODE_NEWFILE);
    if (!mf) {
        fail_stop((CONST_STRPTR) "materialise open");
        return FALSE;
    }
    g_owned_mat = 1;
    if (!amigent_bounded_capture_materialise(c, mf)) {
        Close(mf);
        fail_stop((CONST_STRPTR) "materialise write");
        return FALSE;
    }
    close_ok = Close(mf) ? TRUE : FALSE;
    expect(close_ok, (CONST_STRPTR) "materialise Close ok");
    if (g_halt)
        return FALSE;

    mf = Open((CONST_STRPTR)NS_MAT, MODE_OLDFILE);
    if (!mf) {
        fail_stop((CONST_STRPTR) "materialise reread open");
        return FALSE;
    }
    n = Read(mf, buf, (LONG)sizeof(buf));
    Close(mf);
    if (n < 0) {
        fail_stop((CONST_STRPTR) "materialise reread");
        return FALSE;
    }
    expect((ULONG)n == c->final_store_len, (CONST_STRPTR) "exact persisted length");
    if (g_halt)
        return FALSE;
    if (c->final_store_len && c->store)
        expect(memcmp(buf, c->store, c->final_store_len) == 0,
               (CONST_STRPTR) "exact persisted bytes");
    return !g_halt;
}

static void case_reserve_owned(void)
{
    ULONG budget = 0;
    static ULONG other = 2;

    say((CONST_STRPTR) "CASE reserve_owned");
    expect(amigent_bound_can_admit_new(), (CONST_STRPTR) "slot free");
    expect(amigent_bound_reserve(ECHO_CEILING, &budget, owner()),
           (CONST_STRPTR) "owner reserve");
    expect(!amigent_bound_reserve(ECHO_CEILING, &budget, (APTR)&other),
           (CONST_STRPTR) "competitor refused");
    expect(amigent_bound_owned_ok(ECHO_CEILING, &budget, owner()),
           (CONST_STRPTR) "owner owned_ok");
    amigent_bound_release(owner());
    expect(amigent_bound_can_admit_new(), (CONST_STRPTR) "released");
}

static void case_exact_and_span(void)
{
    struct amigent_bounded_capture *c;
    BPTR out;
    UBYTE block[40];
    LONG w;

    say((CONST_STRPTR) "CASE exact_limit_and_span");
    memset(block, 'X', sizeof block);

    /* Part A: fill exactly to 32, refuse over-ceiling. */
    c = alloc_cap();
    if (!c) {
        fail_stop((CONST_STRPTR) "AllocVec");
        return;
    }
    if (!reserve_ceil(32)) {
        FreeVec(c);
        fail_stop((CONST_STRPTR) "reserve 32");
        return;
    }
    out = amigent_bounded_capture_open(c, 32, 32, FALSE, owner());
    if (!out) {
        if (c->uncertain)
            retain_uncertain(c, (CONST_STRPTR) "open");
        else {
            release_res();
            FreeVec(c);
            fail_stop((CONST_STRPTR) "open");
        }
        return;
    }
    w = Write(out, block, 32);
    expect(w == 32, (CONST_STRPTR) "exact 32");
    if (!g_halt) {
        w = Write(out, block, 1);
        expect(w < 0 && c->sink.tripped, (CONST_STRPTR) "over-ceiling refuse");
    }
    if (!g_halt && !amigent_bounded_capture_finalize(c)) {
        if (c->uncertain) {
            retain_uncertain(c, (CONST_STRPTR) "finalize exact");
            return;
        }
        fail_stop((CONST_STRPTR) "finalize exact");
    }
    if (!g_halt)
        expect(materialise_checked(c), (CONST_STRPTR) "mat exact");
    if (c->uncertain)
        return;
    amigent_bounded_capture_release(c);
    release_res();
    FreeVec(c);
    if (g_halt)
        return;

    /* Part B: spanning write from partial fill. */
    c = alloc_cap();
    if (!c) {
        fail_stop((CONST_STRPTR) "AllocVec2");
        return;
    }
    if (!reserve_ceil(10)) {
        FreeVec(c);
        fail_stop((CONST_STRPTR) "reserve 10");
        return;
    }
    out = amigent_bounded_capture_open(c, 10, 10, FALSE, owner());
    if (!out) {
        if (c->uncertain)
            retain_uncertain(c, (CONST_STRPTR) "open span");
        else {
            release_res();
            FreeVec(c);
            fail_stop((CONST_STRPTR) "open span");
        }
        return;
    }
    w = Write(out, block, 6);
    expect(w == 6, (CONST_STRPTR) "partial 6");
    if (!g_halt) {
        w = Write(out, block, 5);
        expect(w < 0 && c->sink.tripped, (CONST_STRPTR) "span refuse");
    }
    if (!g_halt && !amigent_bounded_capture_finalize(c)) {
        if (c->uncertain) {
            retain_uncertain(c, (CONST_STRPTR) "finalize span");
            return;
        }
        fail_stop((CONST_STRPTR) "finalize span");
    }
    if (!g_halt)
        expect(materialise_checked(c), (CONST_STRPTR) "mat span");
    if (c->uncertain)
        return;
    amigent_bounded_capture_release(c);
    release_res();
    FreeVec(c);
}

static void case_finalize_materialise_echo(void)
{
    struct amigent_bounded_capture *c;
    BPTR in, errfh, out;
    LONG rc;

    say((CONST_STRPTR) "CASE finalize_materialise_echo");
    if (!echo_available()) {
        say((CONST_STRPTR) "STOP: command unavailable (C:Echo) — not a capture failure");
        g_halt = 1;
        return;
    }
    c = alloc_cap();
    if (!c) {
        fail_stop((CONST_STRPTR) "AllocVec");
        return;
    }
    if (!reserve_ceil(ECHO_CEILING)) {
        FreeVec(c);
        fail_stop((CONST_STRPTR) "reserve echo");
        return;
    }
    in = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    errfh = Open((CONST_STRPTR) "NIL:", MODE_NEWFILE);
    if (!in || !errfh) {
        if (in) Close(in);
        if (errfh) Close(errfh);
        release_res();
        FreeVec(c);
        fail_stop((CONST_STRPTR) "NIL:");
        return;
    }
    out = amigent_bounded_capture_open(c, ECHO_CEILING, ECHO_CEILING, FALSE, owner());
    if (!out) {
        Close(in);
        Close(errfh);
        if (c->uncertain)
            retain_uncertain(c, (CONST_STRPTR) "echo open");
        else {
            release_res();
            FreeVec(c);
            fail_stop((CONST_STRPTR) "echo open");
        }
        return;
    }
    rc = SystemTags((CONST_STRPTR)ORACLE_CMD, SYS_Input, in, SYS_Output, out,
                    NP_CloseOutput, FALSE, NP_Error, errfh, NP_CloseError, FALSE,
                    NP_Name, (ULONG) "sa-echo", NP_StackSize, AMIGENT_BOUND_CMD_STACK,
                    NP_WindowPtr, -1, TAG_END);
    Close(in);
    Close(errfh);
    Printf((CONST_STRPTR) "  echo rc=%ld (independent of capture)\n", rc);
    if (!amigent_bounded_capture_finalize(c)) {
        if (c->uncertain)
            retain_uncertain(c, (CONST_STRPTR) "echo finalize");
        else {
            fail_stop((CONST_STRPTR) "echo finalize");
            amigent_bounded_capture_release(c);
            release_res();
            FreeVec(c);
        }
        return;
    }
    expect(c->capture_complete, (CONST_STRPTR) "echo complete");
    expect(c->final_store_len <= ECHO_CEILING, (CONST_STRPTR) "echo within 32");
    expect(!c->final_tripped, (CONST_STRPTR) "echo no trip");
    if (g_halt)
        goto done;
    expect(materialise_checked(c), (CONST_STRPTR) "echo mat");
    if (g_halt)
        goto done;
    expect(oracle_match(c->store, c->final_store_len), (CONST_STRPTR) "echo oracle bytes");
done:
    if (!g_halt || !c->uncertain) {
        amigent_bounded_capture_release(c);
        release_res();
        if (!c->uncertain)
            FreeVec(c);
    }
}

static void case_flood_sticky(void)
{
    struct amigent_bounded_capture *c;
    BPTR in, errfh, out;
    LONG rc;

    say((CONST_STRPTR) "CASE flood_sticky_overflow");
    c = alloc_cap();
    if (!c) {
        fail_stop((CONST_STRPTR) "AllocVec");
        return;
    }
    if (!reserve_ceil(FLOOD_CEILING)) {
        FreeVec(c);
        fail_stop((CONST_STRPTR) "reserve flood");
        return;
    }
    in = Open((CONST_STRPTR) "NIL:", MODE_OLDFILE);
    errfh = Open((CONST_STRPTR) "NIL:", MODE_NEWFILE);
    if (!in || !errfh) {
        if (in) Close(in);
        if (errfh) Close(errfh);
        release_res();
        FreeVec(c);
        fail_stop((CONST_STRPTR) "NIL: flood");
        return;
    }
    out = amigent_bounded_capture_open(c, FLOOD_CEILING, FLOOD_CEILING, FALSE, owner());
    if (!out) {
        Close(in);
        Close(errfh);
        if (c->uncertain)
            retain_uncertain(c, (CONST_STRPTR) "flood open");
        else {
            release_res();
            FreeVec(c);
            fail_stop((CONST_STRPTR) "flood open");
        }
        return;
    }
    /* Absolute staged path — not PATH lookup. */
    rc = SystemTags((CONST_STRPTR)NS_WRITER, SYS_Input, in, SYS_Output, out,
                    NP_CloseOutput, FALSE, NP_Error, errfh, NP_CloseError, FALSE,
                    NP_Name, (ULONG) "sa-flood", NP_StackSize, AMIGENT_BOUND_CMD_STACK,
                    NP_WindowPtr, -1, TAG_END);
    Close(in);
    Close(errfh);
    Printf((CONST_STRPTR) "  flood rc=%ld (not equated to trip)\n", rc);
    if (!amigent_bounded_capture_finalize(c)) {
        if (c->uncertain)
            retain_uncertain(c, (CONST_STRPTR) "flood finalize");
        else {
            fail_stop((CONST_STRPTR) "flood finalize");
            amigent_bounded_capture_release(c);
            release_res();
            FreeVec(c);
        }
        return;
    }
    expect(c->final_tripped, (CONST_STRPTR) "sticky trip");
    expect(c->final_written <= FLOOD_CEILING, (CONST_STRPTR) "within flood ceiling");
    if (g_halt)
        goto done;
    expect(materialise_checked(c), (CONST_STRPTR) "flood mat");
done:
    if (!g_halt || !c->uncertain) {
        amigent_bounded_capture_release(c);
        release_res();
        if (!c->uncertain)
            FreeVec(c);
    }
}

static void case_collision_refusal_probe(void)
{
    BPTR lk;

    say((CONST_STRPTR) "CASE collision_refusal_probe");
    /* Namespace already owned by us — a second CreateDir/claim must see exists. */
    lk = Lock((CONST_STRPTR)NS_ROOT, SHARED_LOCK);
    expect(lk != (BPTR)0, (CONST_STRPTR) "namespace still owned");
    if (lk)
        UnLock(lk);
    /* Simulating external collision: attempt CreateDir again must fail. */
    {
        BPTR c2 = CreateDir((CONST_STRPTR)NS_ROOT);
        expect(c2 == (BPTR)0, (CONST_STRPTR) "second CreateDir refused");
        if (c2)
            UnLock(c2);
    }
}

/* Numerical reserve covering staging + cases + stacks + one uncertain retain. */
static ULONG numerical_reserve(void)
{
    ULONG echo_b = 0, flood_b = 0, sum;

    if (!amigent_bound_budget_bytes_safe(ECHO_CEILING, &echo_b))
        return 0;
    if (!amigent_bound_budget_bytes_safe(FLOOD_CEILING, &flood_b))
        return 0;
    /* binaries band (~64KiB) + uncertainty retain (~capture struct + store) */
    sum = echo_b + flood_b + AMIGENT_BOUND_SAFETY_MARGIN + 65536UL + 8192UL;
    return sum;
}

int main(void)
{
    struct Library *base;
    ULONG need, have;
    STRPTR args;

    g_fail = 0;
    g_halt = 0;
    g_attest_ram = 0;
    g_expect_collision = 0;
    strcpy(g_writer_stage, WRITER_STAGE_DEFAULT);

    args = GetArgStr();
    if (args) {
        if (strstr((char *)args, "ATTEST_RAM"))
            g_attest_ram = 1;
        if (strstr((char *)args, "EXPECT_COLLISION"))
            g_expect_collision = 1;
        {
            char *w = strstr((char *)args, "WRITER=");
            if (w) {
                char *p = w + 7;
                int n = 0;
                while (*p && *p != ' ' && *p != '"' && n < (int)sizeof(g_writer_stage) - 1)
                    g_writer_stage[n++] = *p++;
                g_writer_stage[n] = 0;
            }
        }
    }

    base = OpenLibrary((CONST_STRPTR) "dos.library", 0);
    if (!base)
        return RETURN_FAIL;
    DosBase = base;
    ((struct Process *)FindTask(NULL))->pr_WindowPtr = (APTR)-1L;

    say((CONST_STRPTR) "physical_standalone_harness tip-bound");
    Printf((CONST_STRPTR) "dos.library %ld.%ld  echo_ceiling=%lu flood_ceiling=%lu\n",
           (LONG)DosBase->lib_Version, (LONG)DosBase->lib_Revision,
           ECHO_CEILING, FLOOD_CEILING);

    if (!ram_ok()) {
        fail_stop((CONST_STRPTR) "RAM volatility not attested (Handler or ATTEST_RAM)");
        CloseLibrary(DosBase);
        return RETURN_FAIL;
    }

    need = numerical_reserve();
    have = AvailMem(MEMF_LARGEST);
    Printf((CONST_STRPTR) "reserve need=%lu largest=%lu\n", need, have);
    if (have < need) {
        fail_stop((CONST_STRPTR) "free mem below numerical reserve");
        CloseLibrary(DosBase);
        return RETURN_FAIL;
    }

    if (g_expect_collision) {
        BPTR lk = Lock((CONST_STRPTR)NS_ROOT, SHARED_LOCK);
        if (lk) {
            UnLock(lk);
            say((CONST_STRPTR) "PASS: existing staging namespace collision refused");
            CloseLibrary(DosBase);
            return RETURN_OK;
        }
        fail_stop((CONST_STRPTR) "expected collision missing");
        CloseLibrary(DosBase);
        return RETURN_FAIL;
    }

    if (!claim_namespace()) {
        CloseLibrary(DosBase);
        return RETURN_FAIL;
    }
    if (!stage_writer()) {
        owned_cleanup();
        CloseLibrary(DosBase);
        return RETURN_FAIL;
    }

    /* Exact finite sequence — fail-fast, no further cases after halt. */
    if (!g_halt)
        case_reserve_owned();
    if (!g_halt)
        case_collision_refusal_probe();
    if (!g_halt)
        case_exact_and_span();
    if (!g_halt)
        case_finalize_materialise_echo();
    if (!g_halt)
        case_flood_sticky();

    if (!g_halt)
        owned_cleanup();
    else
        say((CONST_STRPTR) "HALTED: skip cleanup of uncertain retain; operator recovery = reboot");

    CloseLibrary(DosBase);
    if (g_fail || g_halt) {
        Printf((CONST_STRPTR) "%ld FAIL (halt=%ld)\n", (LONG)g_fail, (LONG)g_halt);
        return RETURN_FAIL;
    }
    say((CONST_STRPTR) "ALL PASS");
    return RETURN_OK;
}
