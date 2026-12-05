// The speaker link: PCM straight to the speaker service injected into SceShellUI.
//
// The fused build needs no GTA6-FM and no MP3 stream: the decoded song is already
// 48 kHz stereo int16 (the player's ring), so it goes over UDP 9110 in "VRAD" packets
// and SceShellUI (which owns the console's audio output) plays it. This replaces the
// old MP3 encode -> HTTP stream -> GTA6-FM fetch -> decode chain with one memcpy.
//
// Packet: "VRAD" + u8 type + u8 flags + u16 reserved + u32 seq, then the payload.
//   1 BEGIN   seq = the game's pid (lets the service tag its log lines)
//   2 PCM     int16 stereo interleaved, 48 kHz, at most SPEAKER_PCM_MAX samples*2
//   3 END     play what is buffered, then stop
//   4 PING    service answers "PONG <frames buffered> <state> <volume> <born_ms>"
//   5 VOLUME  u32 0..100
//   6 PAUSE   7 RESUME   8 FLUSH (drop what is buffered: a skip)
#include "speaker.h"
#include "log.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define VR_PORT      9110
#define VR_HDR       12                 // "VRAD" + type + flags + reserved + seq
#define PCM_FRAMES   1152               // one song frame's worth, matches the old MP3 pass
#define PCM_BYTES    (PCM_FRAMES * 4)   // stereo int16

typedef struct {
    char magic[4];
    uint8_t type, flags;
    uint16_t reserved;
    uint32_t seq;
} vr_hdr;

_Static_assert(sizeof(vr_hdr) == VR_HDR, "VRAD header must stay 12 bytes");

static int g_sock = -1;
static struct sockaddr_in g_to;
static uint32_t g_seq;
static int g_open;                       // BEGIN sent, END not yet
static int g_volume = 100;

static int send_pkt(uint8_t type, const void *data, size_t bytes) {
    if (g_sock < 0) return -1;
    uint8_t b[VR_HDR + PCM_BYTES];
    if (bytes > sizeof b - VR_HDR) return -1;
    vr_hdr h = { { 'V', 'R', 'A', 'D' }, type, 0, 0, g_seq++ };
    memcpy(b, &h, sizeof h);
    if (bytes) memcpy(b + VR_HDR, data, bytes);
    ssize_t n = sendto(g_sock, b, VR_HDR + bytes, 0, (struct sockaddr *)&g_to, sizeof g_to);
    return n == (ssize_t)(VR_HDR + bytes) ? 0 : -1;
}

int speaker_open(void) {
    if (g_sock >= 0) return 0;
    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock < 0) { LOG("speaker: no socket"); return -1; }
    memset(&g_to, 0, sizeof g_to);
    g_to.sin_family = AF_INET;
    g_to.sin_port = htons(VR_PORT);
    g_to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // A full send buffer means the service stalled; dropping audio is better than
    // blocking the clock thread that also advances the song markers.
    int sndbuf = 256 * 1024;
    setsockopt(g_sock, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof sndbuf);
    g_open = 0;
    return 0;
}

void speaker_close(void) {
    if (g_sock < 0) return;
    if (g_open) send_pkt(3, NULL, 0);
    close(g_sock);
    g_sock = -1;
    g_open = 0;
}

int speaker_begin(void) {
    if (speaker_open()) return -1;
    g_seq = 0;
    g_open = 1;
    return send_pkt(1, NULL, 0);
}

int speaker_write(const int16_t *pcm, int frames) {
    if (g_sock < 0 || frames <= 0) return -1;
    if (!g_open) speaker_begin();
    int off = 0;
    while (off < frames) {
        int n = frames - off < PCM_FRAMES ? frames - off : PCM_FRAMES;
        if (send_pkt(2, pcm + (size_t)off * 2, (size_t)n * 4)) return -1;
        off += n;
    }
    return 0;
}

int speaker_flush(void) { return g_sock < 0 ? -1 : send_pkt(8, NULL, 0); }

int speaker_pause(int on) { return g_sock < 0 ? -1 : send_pkt(on ? 6 : 7, NULL, 0); }

int speaker_set_volume(int v) {
    uint32_t u = v < 0 ? 0 : v > 100 ? 100 : (uint32_t)v;
    g_volume = (int)u;
    return g_sock < 0 ? -1 : send_pkt(5, &u, 4);
}

int speaker_volume(void) { return g_volume; }

// Is the speaker service answering? Used to tell "no service injected" from "quiet".
int speaker_alive(int wait_ms) {
    if (speaker_open()) return 0;
    if (g_sock < 0) return 0;
    struct timeval tv = { 0, 120 * 1000 };
    setsockopt(g_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int ok = 0;
    for (int t = 0; t < wait_ms / 120 && !ok; t++) {
        if (send_pkt(4, NULL, 0)) break;
        char r[64];
        ssize_t n = recv(g_sock, r, sizeof r - 1, 0);
        if (n > 4 && !memcmp(r, "PONG", 4)) ok = 1;
    }
    struct timeval none = { 0, 0 };
    setsockopt(g_sock, SOL_SOCKET, SO_RCVTIMEO, &none, sizeof none);
    return ok;
}
