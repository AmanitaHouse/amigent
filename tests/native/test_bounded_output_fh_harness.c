/*
 * Host harness for bounded_output_fh.h (C-REQ-3 option D core).
 * Compile:
 *   cc -DAMIGENT_BOUNDED_OUTPUT_HOST -I src/native/amiga/daemon \
 *      -o /tmp/test_bounded_output_fh tests/native/test_bounded_output_fh_harness.c
 */
#include <stdio.h>
#include <string.h>

#define AMIGENT_BOUNDED_OUTPUT_HOST
#include "bounded_output_fh.h"

static int failures;

static void expect(int cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        failures++;
    }
}

int main(void)
{
    struct amigent_bounded_sink s;
    int i;

    failures = 0;

    amigent_bounded_sink_init(&s, 16);
    expect(amigent_bounded_sink_write(&s, 8) == 8, "first write accepted");
    expect(s.written == 8, "written=8");
    expect(amigent_bounded_sink_write(&s, 8) == 8, "fill exactly to ceiling");
    expect(s.written == 16 && !s.tripped, "at ceiling without trip");
    expect(amigent_bounded_sink_write(&s, 1) == -1, "over-ceiling write fails");
    expect(s.tripped && s.last_error == AMIGENT_BOUNDED_ERR_DISK_FULL, "tripped disk full");
    expect(s.written == 16, "written unchanged after refuse");
    expect(s.rejected == 1, "rejected counted");
    expect(amigent_bounded_sink_write(&s, 4) == -1, "subsequent writes fail closed");
    expect(s.written == 16 && s.rejected == 5, "no further growth");
    expect(amigent_bounded_sink_within_ceiling(&s), "still within ceiling");

    amigent_bounded_sink_init(&s, 10);
    expect(amigent_bounded_sink_write(&s, 6) == 6, "partial room setup");
    expect(amigent_bounded_sink_write(&s, 5) == -1, "spanning write refused wholly");
    expect(s.written == 6, "no partial accept");
    expect(s.tripped, "spanning write trips");

    amigent_bounded_sink_init(&s, 0);
    expect(amigent_bounded_sink_write(&s, 1) == -1, "zero ceiling refuses");
    expect(s.written == 0 && s.tripped, "zero ceiling no growth");

    amigent_bounded_sink_init(&s, 100);
    for (i = 0; i < 10; i++)
        expect(amigent_bounded_sink_write(&s, 10) == 10, "flood chunk");
    expect(s.written == 100 && !s.tripped, "flood filled exactly");
    expect(amigent_bounded_sink_write(&s, 50) == -1, "flood surge refused");
    expect(s.written == 100, "flood did not grow past ceiling during run");

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("bounded_output_fh harness: ok");
    return 0;
}
