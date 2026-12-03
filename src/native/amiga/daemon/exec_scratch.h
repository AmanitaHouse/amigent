/*
 * Confined EXEC capture: path checks and ownership-safe disposal.
 *
 * Included by amigentd.c. The host harness
 * tests/native/test_exec_scratch_harness.c compiles the same logic with
 * -DAMIGENT_EXEC_SCRATCH_HOST and mocked delete callbacks.
 *
 * Ownership rule: delete only when the corresponding owned_* flag is set after
 * *this* operation created the object. A collision or failed create must never
 * delete a foreign path.
 */
#ifndef AMIGENT_EXEC_SCRATCH_H
#define AMIGENT_EXEC_SCRATCH_H

#include <string.h>

#ifdef AMIGENT_EXEC_SCRATCH_HOST
typedef int BOOL;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#else
#include <exec/types.h>
#endif

#define AMIGENT_SCRATCH_PATH_MAX 95
#define AMIGENT_SCRATCH_CLEANUP_UNCERTAIN 0
#define AMIGENT_SCRATCH_CLEANUP_REMOVED 1
#define AMIGENT_SCRATCH_CLEANUP_RETAINED 2

struct amigent_scratch {
    char out[AMIGENT_SCRATCH_PATH_MAX + 1];
    char dir[AMIGENT_SCRATCH_PATH_MAX + 1];
    BOOL owned_out;   /* we created the capture file */
    BOOL owned_dir;   /* we created the exclusive namespace directory */
    unsigned long max_bytes;
};

static int amigent_scratch_ci_eq(char a, char b)
{
    if (a >= 'A' && a <= 'Z')
        a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z')
        b = (char)(b - 'A' + 'a');
    return a == b;
}

static BOOL amigent_scratch_ram_prefix(const char *p)
{
    return p && amigent_scratch_ci_eq(p[0], 'r') && amigent_scratch_ci_eq(p[1], 'a') &&
           amigent_scratch_ci_eq(p[2], 'm') && p[3] == ':' && p[4] != 0;
}

static BOOL amigent_scratch_no_dotdot(const char *p)
{
    const char *s = p;

    while (*s) {
        if (s[0] == '.' && s[1] == '.' &&
            (s == p || s[-1] == '/' || s[-1] == ':') &&
            (s[2] == 0 || s[2] == '/'))
            return FALSE;
        s++;
    }
    return TRUE;
}

/* Avoid libc strstr/strrchr/strncmp — Apollo amigentd links -nostdlib. */
static BOOL amigent_scratch_has_double_slash(const char *p)
{
    while (p[0] && p[1]) {
        if (p[0] == '/' && p[1] == '/')
            return TRUE;
        p++;
    }
    return FALSE;
}

static const char *amigent_scratch_last_slash(const char *p)
{
    const char *last = 0;

    while (*p) {
        if (*p == '/')
            last = p;
        p++;
    }
    return last;
}

static BOOL amigent_scratch_prefix8(const char *p, const char *lit8)
{
    int i;

    for (i = 0; i < 8; i++) {
        if (p[i] != lit8[i])
            return FALSE;
    }
    return TRUE;
}

/*
 * Confined capture paths must be: RAM:<root>/amigent-<hex-or-dash-id>/out
 * Fills dir (exclusive namespace) and leaf ("out"). Returns FALSE if invalid.
 */
static BOOL amigent_scratch_path_ok(const char *path, char *dir, int dir_max,
                                    char *leaf, int leaf_max)
{
    const char *slash, *prev, *body;
    int n, dir_len, leaf_len, seg_len, i;

    if (!path || !dir || !leaf || dir_max < 2 || leaf_max < 2)
        return FALSE;
    if (!amigent_scratch_ram_prefix(path))
        return FALSE;
    n = (int)strlen(path);
    if (n < 12 || n > AMIGENT_SCRATCH_PATH_MAX)
        return FALSE;
    body = path + 4;
    if (body[0] == '/' || strchr(body, ':') || amigent_scratch_has_double_slash(body))
        return FALSE;
    if (!amigent_scratch_no_dotdot(path))
        return FALSE;
    slash = amigent_scratch_last_slash(path);
    if (!slash || strcmp(slash + 1, "out") != 0)
        return FALSE;
    dir_len = (int)(slash - path);
    leaf_len = (int)strlen(slash + 1);
    if (dir_len <= 4 || dir_len >= dir_max || leaf_len <= 0 || leaf_len >= leaf_max)
        return FALSE;
    prev = slash - 1;
    while (prev > path + 4 && *prev != '/')
        prev--;
    if (*prev == '/')
        prev++;
    else
        prev = path + 4;
    seg_len = (int)(slash - prev);
    if (seg_len < 8 || !amigent_scratch_prefix8(prev, "amigent-"))
        return FALSE;
    for (i = 8; i < seg_len; i++) {
        char c = prev[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F') || c == '-'))
            return FALSE;
    }
    memcpy(dir, path, (size_t)dir_len);
    dir[dir_len] = 0;
    memcpy(leaf, slash + 1, (size_t)leaf_len);
    leaf[leaf_len] = 0;
    return TRUE;
}

static int amigent_scratch_dispose(struct amigent_scratch *o,
                                   int (*delete_file)(const char *),
                                   int (*delete_dir)(const char *))
{
    int file_ok = 1, dir_ok = 1;
    int had;

    if (!o)
        return AMIGENT_SCRATCH_CLEANUP_UNCERTAIN;
    had = o->owned_out || o->owned_dir;
    if (!had)
        return AMIGENT_SCRATCH_CLEANUP_UNCERTAIN;
    if (o->owned_out) {
        if (delete_file && delete_file(o->out))
            o->owned_out = FALSE;
        else
            file_ok = 0;
    }
    if (o->owned_dir) {
        if (delete_dir && delete_dir(o->dir))
            o->owned_dir = FALSE;
        else
            dir_ok = 0;
    }
    if (file_ok && dir_ok && !o->owned_out && !o->owned_dir)
        return AMIGENT_SCRATCH_CLEANUP_REMOVED;
    return AMIGENT_SCRATCH_CLEANUP_UNCERTAIN;
}

static void amigent_scratch_abandon(struct amigent_scratch *o)
{
    if (!o)
        return;
    o->owned_out = FALSE;
    o->owned_dir = FALSE;
    o->out[0] = 0;
    o->dir[0] = 0;
}

#endif /* AMIGENT_EXEC_SCRATCH_H */
