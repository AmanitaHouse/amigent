/*
 * Finite native writer for R93: emit more bytes than a small capture ceiling.
 * Invoked via SystemTags with SYS_Output redirected to the bounded FH.
 * Rounds and chunk sizes are fixed — cannot spin forever.
 */
#include <proto/dos.h>
#include <string.h>

#define CHUNK 16
#define ROUNDS 8 /* 128 bytes total */

int main(void)
{
    UBYTE buf[CHUNK];
    LONG i, w, total = 0;
    BPTR out = Output();

    memset(buf, 'A', CHUNK);
    for (i = 0; i < ROUNDS; i++) {
        w = Write(out, buf, CHUNK);
        if (w < 0)
            return RETURN_ERROR; /* write failed (e.g. disk full) — not hang */
        total += w;
        if (w < CHUNK)
            break;
    }
    return RETURN_OK;
}
