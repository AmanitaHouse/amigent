/*
 * Native compile-check spike for option D (C-REQ-3).
 *
 * Builds with m68k-amigaos-gcc to prove the counting sink links against
 * Amiga types. It does NOT run SystemTags and does NOT claim that DOS Write
 * failure from a custom FileHandle stops SystemTags growth on ApolloOS —
 * that requires an AmigaOS/ApolloOS runtime (not available in this host
 * feasibility environment).
 *
 * Intended future integration point (documentation only):
 *   runner_main currently: out = Open(scratch); SystemTags(..., SYS_Output, out)
 *   option D: install a FileHandle whose ACTION_WRITE path calls
 *   amigent_bounded_sink_write(); on -1, return ERROR_DISK_FULL to the writer
 *   without accepting bytes past max_bytes; preserve rc/output semantics for
 *   short successful commands (e.g. Echo) under the ceiling.
 */
#include <proto/exec.h>
#include <exec/types.h>

#include "../../../src/native/amiga/daemon/bounded_output_fh.h"

ULONG amigent_bounded_output_fh_spike_probe(ULONG max_bytes, ULONG first, ULONG second)
{
    struct amigent_bounded_sink s;
    LONG n1, n2;

    amigent_bounded_sink_init(&s, max_bytes);
    n1 = amigent_bounded_sink_write(&s, first);
    n2 = amigent_bounded_sink_write(&s, second);
    if (n1 < 0 || (n2 < 0 && !s.tripped))
        return 0;
    return s.written;
}

int main(void)
{
    return amigent_bounded_output_fh_spike_probe(16, 8, 9) == 8 ? 0 : 1;
}
