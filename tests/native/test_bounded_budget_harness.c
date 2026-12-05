/*
 * Host harness: overflow-safe ceiling/budget arithmetic (R96 residual).
 *   cc -DAMIGENT_BOUNDED_OUTPUT_HOST -I src/native/amiga/daemon \
 *      -o /tmp/test_bounded_budget tests/native/test_bounded_budget_harness.c
 */
#include <stdio.h>
#include <stdint.h>

#define AMIGENT_BOUNDED_OUTPUT_HOST
/* Pull pure arithmetic from capture.h (before Amiga-only block). */
#include "bounded_output_capture.h"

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
    ULONG budget = 0;

    failures = 0;

    expect(!amigent_bound_ceiling_ok(0), "zero ceiling refused");
    expect(amigent_bound_ceiling_ok(1), "1 ok");
    expect(amigent_bound_ceiling_ok(AMIGENT_BOUND_CEILING_MAX), "max ok");
    expect(!amigent_bound_ceiling_ok(AMIGENT_BOUND_CEILING_MAX + 1), "max+1 refused");
    expect(!amigent_bound_ceiling_ok(0xFFFFFFFFUL), "u32 max refused as ceiling");

    expect(!amigent_bound_budget_bytes_safe(0, &budget), "budget zero refused");
    expect(amigent_bound_budget_bytes_safe(64, &budget), "budget 64 ok");
    expect(budget == 64UL + 64UL + AMIGENT_BOUND_FIXED_OVERHEAD, "budget 64 formula");
    expect(amigent_bound_budget_bytes_safe(AMIGENT_BOUND_CEILING_MAX, &budget),
           "budget at ceiling max");
    expect(!amigent_bound_budget_bytes_safe(AMIGENT_BOUND_CEILING_MAX + 1, &budget),
           "budget max+1 refused");
    /* 32-bit wraparound candidates */
    expect(!amigent_bound_budget_bytes_safe(0x80000000UL, &budget), "2^31 twin overflow");
    expect(!amigent_bound_budget_bytes_safe(0xFFFFFFFFUL, &budget), "u32 wrap ceiling");
    expect(amigent_bound_budget_bytes(0) == 0, "legacy helper zero");
    expect(amigent_bound_echo_reserve() > amigent_bound_budget_bytes(AMIGENT_BOUND_ECHO_CAPTURE),
           "echo reserve includes margin");

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("bounded_budget harness: ok");
    return 0;
}
