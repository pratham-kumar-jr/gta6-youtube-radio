// GTA VI: starts the user's own GTA6-FM (gta6fm.elf, from the console's storage) through the console's ELF loader,
// so one payload is enough. GTA6-FM isn't part of YT Radio (it has no licence to be): it is only started.
#include "gta.h"
#include "log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define GTA6FM_LOCK_PORT 9118          // GTA6-FM holds this (UDP 127.0.0.1) while it runs
#define LOADER_PORT 9021               // the console's ELF loader (127.0.0.1)

static const char *CANDIDATES[] = {
    "/data/pldmgr/payloads/gta6fm/gta6fm.elf",
    "/data/gta6-fm/gta6fm.elf",
    "/data/gta6-yt-radio/gta6fm.elf",
};

int gta_running(void) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(GTA6FM_LOCK_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int busy = bind(s, (struct sockaddr *)&a, sizeof a) != 0 && errno == EADDRINUSE;
    close(s);
    return busy;
}

const char *gta_elf_path(void) {
    for (size_t i = 0; i < sizeof CANDIDATES / sizeof *CANDIDATES; i++)
        if (!access(CANDIDATES[i], R_OK)) return CANDIDATES[i];
    return NULL;
}

int gta_start(char *msg, size_t mlen) {
    if (gta_running()) { snprintf(msg, mlen, "GTA6-FM is already running"); return 0; }
    const char *path = gta_elf_path();
    if (!path) {
        snprintf(msg, mlen, "gta6fm.elf not found (put it in /data/pldmgr/payloads/gta6fm/)");
        LOG("gta: %s", msg);
        return -1;
    }
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(msg, mlen, "can't read %s", path); return -1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *elf = n > 0 && n < (64 << 20) ? malloc((size_t)n) : NULL;
    size_t got = elf ? fread(elf, 1, (size_t)n, f) : 0;
    fclose(f);
    if (!elf || got != (size_t)n) { free(elf); snprintf(msg, mlen, "can't read %s", path); return -1; }

    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(LOADER_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = -1;
    if (s >= 0 && !connect(s, (struct sockaddr *)&a, sizeof a)) {
        size_t off = 0;
        while (off < (size_t)n) { ssize_t k = write(s, elf + off, (size_t)n - off); if (k <= 0) break; off += (size_t)k; }
        rc = off == (size_t)n ? 0 : -1;
    }
    if (s >= 0) close(s);
    free(elf);
    if (rc) snprintf(msg, mlen, "the ELF loader (port %d) didn't take GTA6-FM", LOADER_PORT);
    else snprintf(msg, mlen, "GTA6-FM started (%s)", path);
    LOG("gta: %s", msg);
    return rc;
}
