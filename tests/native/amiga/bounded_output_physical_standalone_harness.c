/*
 * Physical-specific ApolloOS/standalone bounded-capture harness (R98).
 * NOT production amigentd. NOT AmiGent EXEC. resource_safe_ready stays false.
 *
 * Authorised namespace (exact): RAM:atest-apollo-standalone/
 * Finite cases, fail-fast, owned-only cleanup. Echo ceiling 32. Flood via
 * absolute staged path under the namespace.
 *
 * Staging: binaries are loaded from an existing volatile/read-only source
 * (SELF= / WRITER=). Harness never copies into C:. Writer is staged only into
 * the exclusive RAM namespace after size+SHA-256 verify against APPROVED=.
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
#define ECHO_CEILING   32UL
#define FLOOD_CEILING  64UL
#define ORACLE_CMD     "C:Echo ATEST_ORACLE_OK"
#define ORACLE_OUT     "ATEST_ORACLE_OK"
#define ORACLE_LEN     15UL /* strlen(ATEST_ORACLE_OK) */
/* Defaults: existing disposable/read-only load volume — never C:. */
#define SELF_DEFAULT     "RAM:atest-apollo-load/bounded_output_physical_standalone_harness"
#define WRITER_DEFAULT   "RAM:atest-apollo-load/bounded_flood_writer"
#define APPROVED_DEFAULT "RAM:atest-apollo-load/sa-approved"

static struct Library *DosBase;
static int g_fail;
static int g_halt;
static int g_owned_ns;
static int g_owned_mat;
static int g_owned_writer;
static int g_attest_ram;
static int g_force_assert;
static int g_force_cleanup_fail;
static int g_cleanup_uncertain;
static int g_lifetime_uncertain; /* retain live handler; skip ordinary cleanup */
static ULONG g_owner_tok = 1;
static char g_self_path[108];
static char g_writer_src[108];
static char g_approved_path[108];
static ULONG g_exp_harness_size;
static ULONG g_exp_writer_size;
static char g_exp_harness_sha[65];
static char g_exp_writer_sha[65];
static char g_got_harness_sha[65];
static char g_got_writer_sha[65];


/* --- compact SHA-256 (FIPS 180-4, Brad Conte style) --- */
struct sa_sha256 {
    UBYTE data[64];
    ULONG datalen;
    ULONG bitlen_lo;
    ULONG bitlen_hi;
    ULONG state[8];
};

static ULONG sa_rotr(ULONG x, int n) { return (x >> n) | (x << (32 - n)); }

static void sa_sha256_transform(struct sa_sha256 *ctx, const UBYTE data[])
{
    static const ULONG k[64] = {
        0x428a2f98UL,0x71374491UL,0xb5c0fbcfUL,0xe9b5dba5UL,0x3956c25bUL,0x59f111f1UL,0x923f82a4UL,0xab1c5ed5UL,
        0xd807aa98UL,0x12835b01UL,0x243185beUL,0x550c7dc3UL,0x72be5d74UL,0x80deb1feUL,0x9bdc06a7UL,0xc19bf174UL,
        0xe49b69c1UL,0xefbe4786UL,0x0fc19dc6UL,0x240ca1ccUL,0x2de92c6fUL,0x4a7484aaUL,0x5cb0a9dcUL,0x76f988daUL,
        0x983e5152UL,0xa831c66dUL,0xb00327c8UL,0xbf597fc7UL,0xc6e00bf3UL,0xd5a79147UL,0x06ca6351UL,0x14292967UL,
        0x27b70a85UL,0x2e1b2138UL,0x4d2c6dfcUL,0x53380d13UL,0x650a7354UL,0x766a0abbUL,0x81c2c92eUL,0x92722c85UL,
        0xa2bfe8a1UL,0xa81a664bUL,0xc24b8b70UL,0xc76c51a3UL,0xd192e819UL,0xd6990624UL,0xf40e3585UL,0x106aa070UL,
        0x19a4c116UL,0x1e376c08UL,0x2748774cUL,0x34b0bcb5UL,0x391c0cb3UL,0x4ed8aa4aUL,0x5b9cca4fUL,0x682e6ff3UL,
        0x748f82eeUL,0x78a5636fUL,0x84c87814UL,0x8cc70208UL,0x90befffaUL,0xa4506cebUL,0xbef9a3f7UL,0xc67178f2UL
    };
    ULONG a, b, c, d, e, f, g, h, i, j, t1, t2, m[64];

    for (i = 0, j = 0; i < 16; ++i, j += 4)
        m[i] = ((ULONG)data[j] << 24) | ((ULONG)data[j + 1] << 16) |
               ((ULONG)data[j + 2] << 8) | ((ULONG)data[j + 3]);
    for (; i < 64; ++i)
        m[i] = (sa_rotr(m[i - 2], 17) ^ sa_rotr(m[i - 2], 19) ^ (m[i - 2] >> 10)) + m[i - 7] +
               (sa_rotr(m[i - 15], 7) ^ sa_rotr(m[i - 15], 18) ^ (m[i - 15] >> 3)) + m[i - 16];

    a = ctx->state[0]; b = ctx->state[1]; c = ctx->state[2]; d = ctx->state[3];
    e = ctx->state[4]; f = ctx->state[5]; g = ctx->state[6]; h = ctx->state[7];

    for (i = 0; i < 64; ++i) {
        t1 = h + (sa_rotr(e, 6) ^ sa_rotr(e, 11) ^ sa_rotr(e, 25)) + ((e & f) ^ ((~e) & g)) + k[i] + m[i];
        t2 = (sa_rotr(a, 2) ^ sa_rotr(a, 13) ^ sa_rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sa_sha256_init(struct sa_sha256 *ctx)
{
    ctx->datalen = 0;
    ctx->bitlen_lo = 0;
    ctx->bitlen_hi = 0;
    ctx->state[0] = 0x6a09e667UL;
    ctx->state[1] = 0xbb67ae85UL;
    ctx->state[2] = 0x3c6ef372UL;
    ctx->state[3] = 0xa54ff53aUL;
    ctx->state[4] = 0x510e527fUL;
    ctx->state[5] = 0x9b05688cUL;
    ctx->state[6] = 0x1f83d9abUL;
    ctx->state[7] = 0x5be0cd19UL;
}

static void sa_sha256_update(struct sa_sha256 *ctx, const UBYTE data[], ULONG len)
{
    ULONG i;
    for (i = 0; i < len; ++i) {
        ctx->data[ctx->datalen] = data[i];
        ctx->datalen++;
        if (ctx->datalen == 64) {
            sa_sha256_transform(ctx, ctx->data);
            ctx->bitlen_lo += 512;
            if (ctx->bitlen_lo < 512)
                ctx->bitlen_hi++;
            ctx->datalen = 0;
        }
    }
}

static void sa_sha256_final(struct sa_sha256 *ctx, UBYTE hash[])
{
    ULONG i = ctx->datalen;

    if (ctx->datalen < 56) {
        ctx->data[i++] = 0x80;
        while (i < 56)
            ctx->data[i++] = 0x00;
    } else {
        ctx->data[i++] = 0x80;
        while (i < 64)
            ctx->data[i++] = 0x00;
        sa_sha256_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56);
    }

    ctx->bitlen_lo += ctx->datalen * 8;
    if (ctx->bitlen_lo < ctx->datalen * 8)
        ctx->bitlen_hi++;
    ctx->data[63] = (UBYTE)ctx->bitlen_lo;
    ctx->data[62] = (UBYTE)(ctx->bitlen_lo >> 8);
    ctx->data[61] = (UBYTE)(ctx->bitlen_lo >> 16);
    ctx->data[60] = (UBYTE)(ctx->bitlen_lo >> 24);
    ctx->data[59] = (UBYTE)ctx->bitlen_hi;
    ctx->data[58] = (UBYTE)(ctx->bitlen_hi >> 8);
    ctx->data[57] = (UBYTE)(ctx->bitlen_hi >> 16);
    ctx->data[56] = (UBYTE)(ctx->bitlen_hi >> 24);
    sa_sha256_transform(ctx, ctx->data);

    for (i = 0; i < 4; ++i) {
        hash[i] = (UBYTE)((ctx->state[0] >> (24 - i * 8)) & 0xff);
        hash[i + 4] = (UBYTE)((ctx->state[1] >> (24 - i * 8)) & 0xff);
        hash[i + 8] = (UBYTE)((ctx->state[2] >> (24 - i * 8)) & 0xff);
        hash[i + 12] = (UBYTE)((ctx->state[3] >> (24 - i * 8)) & 0xff);
        hash[i + 16] = (UBYTE)((ctx->state[4] >> (24 - i * 8)) & 0xff);
        hash[i + 20] = (UBYTE)((ctx->state[5] >> (24 - i * 8)) & 0xff);
        hash[i + 24] = (UBYTE)((ctx->state[6] >> (24 - i * 8)) & 0xff);
        hash[i + 28] = (UBYTE)((ctx->state[7] >> (24 - i * 8)) & 0xff);
    }
}

static void sa_hex32(const UBYTE dig[32], char out[65])
{
    static const char *hex = "0123456789abcdef";
    int i;
    for (i = 0; i < 32; i++) {
        out[i * 2] = hex[(dig[i] >> 4) & 0xf];
        out[i * 2 + 1] = hex[dig[i] & 0xf];
    }
    out[64] = 0;
}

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
    ULONG wlen = ORACLE_LEN;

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

static BOOL path_is_c_device(CONST_STRPTR path)
{
    /* Refuse C: as staging/source for this experiment (persistent-write contradiction). */
    if (!path)
        return FALSE;
    if ((path[0] == 'C' || path[0] == 'c') && path[1] == ':')
        return TRUE;
    return FALSE;
}

static ULONG parse_ulong(const char *p)
{
    ULONG v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10UL + (ULONG)(*p - '0');
        p++;
    }
    return v;
}

static BOOL hash_file(CONST_STRPTR path, ULONG *out_size, char out_sha[65])
{
    BPTR fh;
    struct sa_sha256 ctx;
    UBYTE buf[512];
    UBYTE dig[32];
    LONG n;
    ULONG total = 0;

    fh = Open(path, MODE_OLDFILE);
    if (!fh)
        return FALSE;
    sa_sha256_init(&ctx);
    while ((n = Read(fh, buf, (LONG)sizeof(buf))) > 0) {
        sa_sha256_update(&ctx, buf, (ULONG)n);
        total += (ULONG)n;
    }
    if (n < 0) {
        Close(fh);
        return FALSE;
    }
    if (!Close(fh))
        return FALSE;
    sa_sha256_final(&ctx, dig);
    sa_hex32(dig, out_sha);
    *out_size = total;
    return TRUE;
}

static BOOL load_approved(void)
{
    BPTR fh;
    char line[160];
    int got_h = 0, got_w = 0;
    int i, n;
    LONG ch;

    fh = Open((CONST_STRPTR)g_approved_path, MODE_OLDFILE);
    if (!fh) {
        fail_stop((CONST_STRPTR) "APPROVED digests file missing");
        return FALSE;
    }
    g_exp_harness_size = 0;
    g_exp_writer_size = 0;
    g_exp_harness_sha[0] = 0;
    g_exp_writer_sha[0] = 0;
    while (got_h + got_w < 2) {
        n = 0;
        for (;;) {
            ch = FGetC(fh);
            if (ch < 0 || ch == '\n' || ch == '\r')
                break;
            if (n < (int)sizeof(line) - 1)
                line[n++] = (char)ch;
        }
        if (ch < 0 && n == 0)
            break;
        line[n] = 0;
        if (n == 0)
            continue;
        if (strncmp(line, "harness ", 8) == 0) {
            char *p = line + 8;
            i = 0;
            while (*p && *p != ' ' && i < 64)
                g_exp_harness_sha[i++] = *p++;
            g_exp_harness_sha[i] = 0;
            while (*p == ' ')
                p++;
            g_exp_harness_size = parse_ulong(p);
            got_h = 1;
        } else if (strncmp(line, "writer ", 7) == 0) {
            char *p = line + 7;
            i = 0;
            while (*p && *p != ' ' && i < 64)
                g_exp_writer_sha[i++] = *p++;
            g_exp_writer_sha[i] = 0;
            while (*p == ' ')
                p++;
            g_exp_writer_size = parse_ulong(p);
            got_w = 1;
        }
    }
    Close(fh);
    if (!got_h || !got_w || g_exp_harness_size == 0 || g_exp_writer_size == 0 ||
        strlen(g_exp_harness_sha) != 64 || strlen(g_exp_writer_sha) != 64) {
        fail_stop((CONST_STRPTR) "APPROVED digests malformed");
        return FALSE;
    }
    return TRUE;
}

static BOOL verify_binaries(void)
{
    ULONG sz = 0;

    if (path_is_c_device(g_self_path) || path_is_c_device(g_writer_src) ||
        path_is_c_device(g_approved_path)) {
        fail_stop((CONST_STRPTR) "C: staging/source refused (no persistent writes)");
        return FALSE;
    }
    if (!load_approved())
        return FALSE;
    if (!hash_file((CONST_STRPTR)g_self_path, &sz, g_got_harness_sha)) {
        fail_stop((CONST_STRPTR) "SELF binary unreadable");
        return FALSE;
    }
    expect(sz == g_exp_harness_size, (CONST_STRPTR) "SELF size matches APPROVED");
    if (g_halt)
        return FALSE;
    expect(strcmp(g_got_harness_sha, g_exp_harness_sha) == 0,
           (CONST_STRPTR) "SELF sha256 matches APPROVED");
    if (g_halt)
        return FALSE;
    if (!hash_file((CONST_STRPTR)g_writer_src, &sz, g_got_writer_sha)) {
        fail_stop((CONST_STRPTR) "WRITER source unreadable");
        return FALSE;
    }
    expect(sz == g_exp_writer_size, (CONST_STRPTR) "WRITER size matches APPROVED");
    if (g_halt)
        return FALSE;
    expect(strcmp(g_got_writer_sha, g_exp_writer_sha) == 0,
           (CONST_STRPTR) "WRITER sha256 matches APPROVED");
    if (g_halt)
        return FALSE;
    Printf((CONST_STRPTR) "verified SELF size=%lu sha=%s\n", g_exp_harness_size,
           (ULONG)g_got_harness_sha);
    Printf((CONST_STRPTR) "verified WRITER size=%lu sha=%s\n", g_exp_writer_size,
           (ULONG)g_got_writer_sha);
    return !g_halt;
}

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

/*
 * Owned-only cleanup. On delete failure: preserve ownership flags, mark
 * cleanup uncertain, never claim success.
 */
static BOOL owned_cleanup(void)
{
    BPTR lk;
    BOOL ok = TRUE;

    if (g_force_cleanup_fail) {
        say((CONST_STRPTR) "FORCE_CLEANUP_FAIL: preserving ownership; cleanup uncertain");
        g_cleanup_uncertain = 1;
        g_fail++;
        g_halt = 1;
        return FALSE;
    }

    if (g_owned_mat) {
        if (!DeleteFile((CONST_STRPTR)NS_MAT)) {
            fail_stop((CONST_STRPTR) "owned mat-out delete failed");
            g_cleanup_uncertain = 1;
            ok = FALSE;
        } else {
            g_owned_mat = 0;
        }
    }
    if (g_owned_writer) {
        if (!DeleteFile((CONST_STRPTR)NS_WRITER)) {
            fail_stop((CONST_STRPTR) "owned writer delete failed");
            g_cleanup_uncertain = 1;
            ok = FALSE;
        } else {
            g_owned_writer = 0;
        }
    }
    if (g_owned_ns) {
        if (!DeleteFile((CONST_STRPTR)NS_ROOT)) {
            fail_stop((CONST_STRPTR) "owned namespace delete failed");
            g_cleanup_uncertain = 1;
            ok = FALSE;
        } else {
            g_owned_ns = 0;
        }
    }

    lk = Lock((CONST_STRPTR)NS_ROOT, SHARED_LOCK);
    if (lk) {
        UnLock(lk);
        fail_stop((CONST_STRPTR) "namespace still present after cleanup");
        g_cleanup_uncertain = 1;
        ok = FALSE;
    } else if (ok) {
        say((CONST_STRPTR) "cleanup ok: namespace absent");
    }

    if (g_cleanup_uncertain) {
        Printf((CONST_STRPTR)
               "ownership retained for recovery: ns=%ld mat=%ld writer=%ld\n",
               (LONG)g_owned_ns, (LONG)g_owned_mat, (LONG)g_owned_writer);
    }
    return ok;
}

/*
 * Stage writer into exclusive RAM namespace only.
 * Bound copy to exact APPROVED writer length; reject read errors;
 * ownership recorded immediately on MODE_NEWFILE create.
 */
static BOOL stage_writer(void)
{
    BPTR from, to;
    UBYTE buf[512];
    LONG n, want, got;
    ULONG copied = 0;
    struct sa_sha256 ctx;
    UBYTE dig[32];
    char sha[65];

    from = Open((CONST_STRPTR)g_writer_src, MODE_OLDFILE);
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
    /* Ownership recorded immediately upon creation. */
    g_owned_writer = 1;

    sa_sha256_init(&ctx);
    while (copied < g_exp_writer_size) {
        want = (LONG)sizeof(buf);
        if ((ULONG)want > g_exp_writer_size - copied)
            want = (LONG)(g_exp_writer_size - copied);
        n = Read(from, buf, want);
        if (n < 0) {
            Close(from);
            Close(to);
            fail_stop((CONST_STRPTR) "writer stage read error");
            return FALSE;
        }
        if (n == 0) {
            Close(from);
            Close(to);
            fail_stop((CONST_STRPTR) "writer stage short read");
            return FALSE;
        }
        if (n != want) {
            /* Partial read shorter than requested remaining — still accept if exact total later. */
        }
        got = Write(to, buf, n);
        if (got != n) {
            Close(from);
            Close(to);
            fail_stop((CONST_STRPTR) "writer stage write failed");
            return FALSE;
        }
        sa_sha256_update(&ctx, buf, (ULONG)n);
        copied += (ULONG)n;
    }
    /* Reject surplus bytes beyond approved length. */
    n = Read(from, buf, 1);
    if (n > 0) {
        Close(from);
        Close(to);
        fail_stop((CONST_STRPTR) "writer stage longer than APPROVED");
        return FALSE;
    }
    if (n < 0) {
        Close(from);
        Close(to);
        fail_stop((CONST_STRPTR) "writer stage trailing read error");
        return FALSE;
    }
    Close(from);
    if (!Close(to)) {
        fail_stop((CONST_STRPTR) "writer stage Close failed");
        return FALSE;
    }
    if (copied != g_exp_writer_size) {
        fail_stop((CONST_STRPTR) "writer stage length mismatch");
        return FALSE;
    }
    sa_sha256_final(&ctx, dig);
    sa_hex32(dig, sha);
    if (strcmp(sha, g_exp_writer_sha) != 0) {
        fail_stop((CONST_STRPTR) "staged writer sha256 mismatch");
        return FALSE;
    }
    Printf((CONST_STRPTR) "staged writer absolute path %s len=%lu\n",
           (ULONG)NS_WRITER, g_exp_writer_size);
    return TRUE;
}

static struct amigent_bounded_capture *alloc_cap(void)
{
    return (struct amigent_bounded_capture *)AllocVec(
        sizeof(struct amigent_bounded_capture), MEMF_PUBLIC | MEMF_CLEAR);
}

static void retain_uncertain(struct amigent_bounded_capture *c, CONST_STRPTR why)
{
    Printf((CONST_STRPTR) "UNCERTAIN-HALT: %s — retain capture; no FreeSignal/FreeVec\n",
           (ULONG)why);
    g_halt = 1;
    g_fail++;
    g_lifetime_uncertain = 1; /* do not assume safe termination for ordinary cleanup */
    (void)c;
    release_res();
}

/*
 * Always perform safe teardown after capture creation.
 * If lifetime remains uncertain: retain and halt (no FreeSignal/FreeVec).
 */
static void capture_safe_teardown(struct amigent_bounded_capture *c, BOOL do_materialise)
{
    if (!c)
        return;
    if (c->uncertain) {
        retain_uncertain(c, (CONST_STRPTR) "already uncertain");
        return;
    }
    if (c->usable && (c->fh_live || (c->handler && !c->dead))) {
        if (!amigent_bounded_capture_finalize(c)) {
            if (c->uncertain) {
                retain_uncertain(c, (CONST_STRPTR) "teardown finalize");
                return;
            }
            fail_stop((CONST_STRPTR) "teardown finalize failed-closed");
        }
    }
    if (c->uncertain)
        return;
    if (do_materialise && !g_halt && c->capture_complete) {
        /* caller already materialised or will skip */
    }
    amigent_bounded_capture_release(c);
    release_res();
    FreeVec(c);
    say((CONST_STRPTR) "capture teardown complete");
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
    BOOL mat_ok;

    say((CONST_STRPTR) "CASE exact_limit_and_span");
    memset(block, 'X', sizeof block);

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
    if (g_force_assert) {
        expect(FALSE, (CONST_STRPTR) "forced assertion after capture create");
        capture_safe_teardown(c, FALSE);
        say((CONST_STRPTR) "assertion-failure teardown done");
        return;
    }
    w = Write(out, block, 32);
    expect(w == 32, (CONST_STRPTR) "exact 32 write");
    if (!g_halt) {
        w = Write(out, block, 1);
        expect(w < 0 && c->sink.tripped, (CONST_STRPTR) "over-ceiling refuse");
    }
    /* Always finalize/teardown after create — even if asserts failed. */
    if (!c->uncertain && c->fh_live) {
        if (!amigent_bounded_capture_finalize(c)) {
            if (c->uncertain) {
                retain_uncertain(c, (CONST_STRPTR) "finalize exact");
                return;
            }
            fail_stop((CONST_STRPTR) "finalize exact");
        }
    }
    if (!g_halt && !c->uncertain) {
        expect(c->final_store_len == 32UL, (CONST_STRPTR) "exact accepted length 32");
        expect(c->final_tripped, (CONST_STRPTR) "exact over-ceiling tripped");
        mat_ok = materialise_checked(c);
        expect(mat_ok, (CONST_STRPTR) "mat exact");
    }
    if (c->uncertain)
        return;
    amigent_bounded_capture_release(c);
    release_res();
    FreeVec(c);
    say((CONST_STRPTR) "capture teardown complete");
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
    if (!c->uncertain && c->fh_live) {
        if (!amigent_bounded_capture_finalize(c)) {
            if (c->uncertain) {
                retain_uncertain(c, (CONST_STRPTR) "finalize span");
                return;
            }
            fail_stop((CONST_STRPTR) "finalize span");
        }
    }
    if (!g_halt && !c->uncertain) {
        expect(c->final_store_len == 6UL, (CONST_STRPTR) "span accepted length 6");
        mat_ok = materialise_checked(c);
        expect(mat_ok, (CONST_STRPTR) "mat span");
    }
    if (c->uncertain)
        return;
    amigent_bounded_capture_release(c);
    release_res();
    FreeVec(c);
    say((CONST_STRPTR) "capture teardown complete");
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
    Printf((CONST_STRPTR) "  echo rc=%ld\n", rc);
    expect(rc == 0, (CONST_STRPTR) "echo rc == 0");
    if (!c->uncertain && c->fh_live) {
        if (!amigent_bounded_capture_finalize(c)) {
            if (c->uncertain) {
                retain_uncertain(c, (CONST_STRPTR) "echo finalize");
                return;
            }
            fail_stop((CONST_STRPTR) "echo finalize");
            capture_safe_teardown(c, FALSE);
            return;
        }
    }
    if (c->uncertain)
        return;
    if (!g_halt) {
        expect(c->capture_complete, (CONST_STRPTR) "echo complete");
        expect(c->final_store_len <= ECHO_CEILING, (CONST_STRPTR) "echo within 32");
        expect(!c->final_tripped, (CONST_STRPTR) "echo no trip");
        expect(oracle_match(c->store, c->final_store_len),
               (CONST_STRPTR) "echo oracle bytes");
        /* Normalised oracle length is ORACLE_LEN (+ optional CR/LF already stripped in match). */
        {
            ULONG n = c->final_store_len;
            if (n >= 2 && c->store[n - 2] == '\r' && c->store[n - 1] == '\n')
                n -= 2;
            else if (n >= 1 && (c->store[n - 1] == '\n' || c->store[n - 1] == '\r'))
                n -= 1;
            expect(n == ORACLE_LEN, (CONST_STRPTR) "echo normalised length");
        }
    }
    if (!g_halt)
        expect(materialise_checked(c), (CONST_STRPTR) "echo mat");
    if (c->uncertain)
        return;
    amigent_bounded_capture_release(c);
    release_res();
    FreeVec(c);
    say((CONST_STRPTR) "capture teardown complete");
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
    rc = SystemTags((CONST_STRPTR)NS_WRITER, SYS_Input, in, SYS_Output, out,
                    NP_CloseOutput, FALSE, NP_Error, errfh, NP_CloseError, FALSE,
                    NP_Name, (ULONG) "sa-flood", NP_StackSize, AMIGENT_BOUND_CMD_STACK,
                    NP_WindowPtr, -1, TAG_END);
    Close(in);
    Close(errfh);
    Printf((CONST_STRPTR) "  flood rc=%ld (not equated to trip)\n", rc);
    if (!c->uncertain && c->fh_live) {
        if (!amigent_bounded_capture_finalize(c)) {
            if (c->uncertain) {
                retain_uncertain(c, (CONST_STRPTR) "flood finalize");
                return;
            }
            fail_stop((CONST_STRPTR) "flood finalize");
            capture_safe_teardown(c, FALSE);
            return;
        }
    }
    if (c->uncertain)
        return;
    if (!g_halt) {
        expect(c->final_tripped, (CONST_STRPTR) "sticky trip");
        expect(c->final_written <= FLOOD_CEILING, (CONST_STRPTR) "within flood ceiling");
        expect(c->final_store_len == FLOOD_CEILING,
               (CONST_STRPTR) "flood accepted length 64");
        expect(materialise_checked(c), (CONST_STRPTR) "flood mat");
    }
    if (c->uncertain)
        return;
    amigent_bounded_capture_release(c);
    release_res();
    FreeVec(c);
    say((CONST_STRPTR) "capture teardown complete");
}

static void case_collision_refusal_probe(void)
{
    BPTR lk;

    say((CONST_STRPTR) "CASE collision_refusal_probe");
    lk = Lock((CONST_STRPTR)NS_ROOT, SHARED_LOCK);
    expect(lk != (BPTR)0, (CONST_STRPTR) "namespace still owned");
    if (lk)
        UnLock(lk);
    {
        BPTR c2 = CreateDir((CONST_STRPTR)NS_ROOT);
        expect(c2 == (BPTR)0, (CONST_STRPTR) "second CreateDir refused");
        if (c2)
            UnLock(c2);
    }
}

static ULONG numerical_reserve(void)
{
    ULONG echo_b = 0, flood_b = 0, sum;

    if (!amigent_bound_budget_bytes_safe(ECHO_CEILING, &echo_b))
        return 0;
    if (!amigent_bound_budget_bytes_safe(FLOOD_CEILING, &flood_b))
        return 0;
    sum = echo_b + flood_b + AMIGENT_BOUND_SAFETY_MARGIN + 65536UL + 8192UL;
    return sum;
}

static void copy_arg(char *dst, int dstsz, const char *p)
{
    int n = 0;
    while (*p && *p != ' ' && *p != '"' && n < dstsz - 1)
        dst[n++] = *p++;
    dst[n] = 0;
}

int main(void)
{
    struct Library *base;
    ULONG need, have;
    STRPTR args;
    BOOL cleanup_ok;

    g_fail = 0;
    g_halt = 0;
    g_attest_ram = 0;
    g_force_assert = 0;
    g_force_cleanup_fail = 0;
    g_cleanup_uncertain = 0;
    g_lifetime_uncertain = 0;
    strcpy(g_self_path, SELF_DEFAULT);
    strcpy(g_writer_src, WRITER_DEFAULT);
    strcpy(g_approved_path, APPROVED_DEFAULT);

    args = GetArgStr();
    if (args) {
        if (strstr((char *)args, "ATTEST_RAM"))
            g_attest_ram = 1;
        if (strstr((char *)args, "FORCE_ASSERT"))
            g_force_assert = 1;
        if (strstr((char *)args, "FORCE_CLEANUP_FAIL"))
            g_force_cleanup_fail = 1;
        {
            char *p;
            if ((p = strstr((char *)args, "SELF=")))
                copy_arg(g_self_path, (int)sizeof(g_self_path), p + 5);
            if ((p = strstr((char *)args, "WRITER=")))
                copy_arg(g_writer_src, (int)sizeof(g_writer_src), p + 7);
            if ((p = strstr((char *)args, "APPROVED=")))
                copy_arg(g_approved_path, (int)sizeof(g_approved_path), p + 9);
        }
    }

    base = OpenLibrary((CONST_STRPTR) "dos.library", 0);
    if (!base)
        return RETURN_FAIL;
    DosBase = base;
    ((struct Process *)FindTask(NULL))->pr_WindowPtr = (APTR)-1L;

    say((CONST_STRPTR) "physical_standalone_harness tip-bound R99");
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

    if (!verify_binaries()) {
        CloseLibrary(DosBase);
        return RETURN_FAIL;
    }

    if (!claim_namespace()) {
        /* Ordinary path: existing namespace => FAIL-STOP (no EXPECT_COLLISION special case). */
        CloseLibrary(DosBase);
        return RETURN_FAIL;
    }
    if (!stage_writer()) {
        owned_cleanup();
        CloseLibrary(DosBase);
        return RETURN_FAIL;
    }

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

    /*
     * Ordinary FAIL-STOP / FORCE_ASSERT: capture torn down safely — owned RAM
     * cleanup proceeds. Genuine lifetime uncertainty: skip ordinary cleanup that
     * assumes safe termination; preserve ownership; operator recovery = reboot.
     */
    if (g_lifetime_uncertain) {
        cleanup_ok = FALSE;
        g_cleanup_uncertain = 1;
        say((CONST_STRPTR)
            "SKIP ordinary cleanup: lifetime uncertain; ownership preserved; recovery = reboot");
        Printf((CONST_STRPTR)
               "ownership retained for recovery: ns=%ld mat=%ld writer=%ld\n",
               (LONG)g_owned_ns, (LONG)g_owned_mat, (LONG)g_owned_writer);
    } else {
        cleanup_ok = owned_cleanup();
        if (!cleanup_ok) {
            say((CONST_STRPTR) "CLEANUP-FAIL: ownership preserved for recovery");
        }
    }

    CloseLibrary(DosBase);
    if (g_fail || g_halt || !cleanup_ok || g_cleanup_uncertain || g_lifetime_uncertain ||
        g_owned_ns || g_owned_mat || g_owned_writer) {
        Printf((CONST_STRPTR)
               "%ld FAIL (halt=%ld cleanup_ok=%ld uncertain=%ld owned ns=%ld mat=%ld writer=%ld)\n",
               (LONG)g_fail, (LONG)g_halt, (LONG)cleanup_ok, (LONG)g_lifetime_uncertain,
               (LONG)g_owned_ns, (LONG)g_owned_mat, (LONG)g_owned_writer);
        return RETURN_FAIL;
    }
    say((CONST_STRPTR) "ALL PASS");
    return RETURN_OK;
}
