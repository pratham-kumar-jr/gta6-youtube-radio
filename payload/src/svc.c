// Start the speaker service: send the embedded service ELF to the console's ELF loader.
//
// The service runs as its own process and injects the audio thread into SceShellUI (it
// is the only way to reach the console's audio output from a payload). This is the same
// hand-off GTA6-FM did; in the fused build there is no GTA6-FM, so the payload owns it.
#include "svc.h"
#include "log.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define LOADER_PORT 9021
#define VR_PORT     9110
#define VR_HDR      12

extern uint8_t vr_svc_elf_start[];
extern uint8_t vr_svc_elf_end[];

int svc_size(void) { return (int)(vr_svc_elf_end - vr_svc_elf_start); }

// One PING; the service answers "PONG ..." only if it is up and injected.
static int ping(int wait_ms) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    struct timeval tv = { 0, 120 * 1000 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(VR_PORT);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    struct { char magic[4]; uint8_t type, flags; uint16_t reserved; uint32_t seq; } p = { { 'V', 'R', 'A', 'D' }, 4, 0, 0, 0 };
    int ok = 0;
    for (int t = 0; t < wait_ms / 120 && !ok; t++) {
        sendto(s, &p, sizeof p, 0, (struct sockaddr *)&to, sizeof to);
        char r[64];
        ssize_t n = recv(s, r, sizeof r - 1, 0);
        if (n > 4 && !memcmp(r, "PONG", 4)) ok = 1;
    }
    close(s);
    return ok;
}

int svc_alive(int wait_ms) { return ping(wait_ms); }

// A service left over from an earlier run (or from GTA6-FM) would keep the port; ask it
// to quit so the copy we are about to start owns the audio output.
static void quit_old(void) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(VR_PORT);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct { char magic[4]; uint8_t type, flags; uint16_t reserved; uint32_t seq; } q = { { 'V', 'R', 'A', 'D' }, 9, 0, 0, 1 };
    sendto(s, &q, sizeof q, 0, (struct sockaddr *)&to, sizeof to);
    close(s);
}

int svc_start(void) {
    if (ping(250)) {
        LOG("service: an older speaker service is up, asking it to quit");
        quit_old();
        usleep(2000000);
    }
    if (!svc_size()) { LOG("service: no service ELF embedded"); return -1; }

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { LOG("service: no socket"); return -1; }
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(LOADER_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof a)) {
        LOG("service: the ELF loader (port %d) is not reachable", LOADER_PORT);
        close(s);
        return -1;
    }
    size_t n = (size_t)svc_size(), off = 0;
    const uint8_t *b = vr_svc_elf_start;
    while (off < n) {
        ssize_t k = write(s, b + off, n - off);
        if (k <= 0) break;
        off += (size_t)k;
    }
    close(s);
    if (off != n) { LOG("service: sent %zu of %zu bytes", off, n); return -1; }
    LOG("service: %zu bytes sent to the loader", n);

    for (int i = 0; i < 40; i++) {
        if (ping(250)) { LOG("service: speaker service is up"); return 1; }
    }
    LOG("service: sent, but it never answered a PING");
    return 0;
}
