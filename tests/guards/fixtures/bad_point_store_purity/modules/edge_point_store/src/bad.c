#include <uv.h>

static int g_mutable;
static const char *g_table = "points.yaml";

int bad_entry(void) {
    void *p = malloc(4);

    (void)p;
    return g_mutable;
}
