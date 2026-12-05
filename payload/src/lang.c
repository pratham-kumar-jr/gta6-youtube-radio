#include "lang.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *g_dir = ".";

void lang_set_dir(const char *data_dir) { g_dir = data_dir; }

// English unless state.txt says lang=es (on a computer, also $LANG=es*).
int lang_es(void) {
    static int cached = -1;
    if (cached >= 0) return cached;
    cached = 0;
    char path[512], line[128];
    snprintf(path, sizeof path, "%s/state.txt", g_dir);
    FILE *f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) if (!strncmp(line, "lang=es", 7)) cached = 1;
        fclose(f);
    }
#ifndef YTR_PS5
    const char *l = getenv("LANG");
    if (l && !strncmp(l, "es", 2)) cached = 1;
#endif
    return cached;
}
