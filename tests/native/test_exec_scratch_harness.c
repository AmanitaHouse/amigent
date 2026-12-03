/*
 * Host-executable harness for exec_scratch.h ownership and path logic.
 * Compile: cc -DAMIGENT_EXEC_SCRATCH_HOST -I src/native/amiga/daemon \
 *             -o /tmp/test_exec_scratch tests/native/test_exec_scratch_harness.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AMIGENT_EXEC_SCRATCH_HOST
#include "exec_scratch.h"

static int deleted_file;
static int deleted_dir;
static char last_deleted[128];
static int delete_fail;

static int mock_delete_file(const char *path)
{
    if (delete_fail)
        return 0;
    deleted_file++;
    snprintf(last_deleted, sizeof last_deleted, "%s", path ? path : "");
    return 1;
}

static int mock_delete_dir(const char *path)
{
    if (delete_fail)
        return 0;
    deleted_dir++;
    snprintf(last_deleted, sizeof last_deleted, "%s", path ? path : "");
    return 1;
}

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
    char dir[96], leaf[16];
    struct amigent_scratch o;

    failures = 0;

    expect(amigent_scratch_path_ok("RAM:amigent-tmp/amigent-abc-1/out", dir, sizeof dir,
                                   leaf, sizeof leaf),
           "valid path accepted");
    expect(strcmp(dir, "RAM:amigent-tmp/amigent-abc-1") == 0, "parent split");
    expect(strcmp(leaf, "out") == 0, "leaf out");

    expect(!amigent_scratch_path_ok("T:amigent-tmp/amigent-abc-1/out", dir, sizeof dir,
                                    leaf, sizeof leaf),
           "T: refused");
    expect(!amigent_scratch_path_ok("RAM:../x/amigent-abc-1/out", dir, sizeof dir,
                                    leaf, sizeof leaf),
           ".. refused");
    expect(!amigent_scratch_path_ok("RAM:amigent-tmp/foreign/out", dir, sizeof dir,
                                    leaf, sizeof leaf),
           "non-amigent namespace refused");
    expect(!amigent_scratch_path_ok("RAM:amigent-tmp/amigent-abc-1/data", dir, sizeof dir,
                                    leaf, sizeof leaf),
           "non-out leaf refused");

    /* Collision / pre-create: abandon must not delete. */
    memset(&o, 0, sizeof o);
    strncpy(o.out, "RAM:amigent-tmp/amigent-abc-1/out", sizeof o.out - 1);
    strncpy(o.dir, "RAM:amigent-tmp/amigent-abc-1", sizeof o.dir - 1);
    deleted_file = deleted_dir = 0;
    amigent_scratch_abandon(&o);
    expect(amigent_scratch_dispose(&o, mock_delete_file, mock_delete_dir) ==
               AMIGENT_SCRATCH_CLEANUP_UNCERTAIN,
           "abandon then dispose is uncertain (nothing owned)");
    expect(deleted_file == 0 && deleted_dir == 0, "no delete without ownership");

    /* Owned dispose deletes only owned objects. */
    memset(&o, 0, sizeof o);
    strncpy(o.out, "RAM:amigent-tmp/amigent-abc-1/out", sizeof o.out - 1);
    strncpy(o.dir, "RAM:amigent-tmp/amigent-abc-1", sizeof o.dir - 1);
    o.owned_out = TRUE;
    o.owned_dir = TRUE;
    deleted_file = deleted_dir = delete_fail = 0;
    expect(amigent_scratch_dispose(&o, mock_delete_file, mock_delete_dir) ==
               AMIGENT_SCRATCH_CLEANUP_REMOVED,
           "owned dispose reports removed");
    expect(deleted_file == 1 && deleted_dir == 1, "owned file and dir deleted");
    expect(!o.owned_out && !o.owned_dir, "ownership cleared");

    /* Failed DeleteFile → uncertain, flags remain so a retry could try again. */
    memset(&o, 0, sizeof o);
    strncpy(o.out, "RAM:amigent-tmp/amigent-abc-2/out", sizeof o.out - 1);
    o.owned_out = TRUE;
    delete_fail = 1;
    deleted_file = 0;
    expect(amigent_scratch_dispose(&o, mock_delete_file, mock_delete_dir) ==
               AMIGENT_SCRATCH_CLEANUP_UNCERTAIN,
           "failed delete is uncertain");
    expect(o.owned_out, "ownership retained after failed delete");

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("ok");
    return 0;
}
