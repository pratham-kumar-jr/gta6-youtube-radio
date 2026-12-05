// Ranged download + a small WebM (Matroska) demuxer that only looks for the Opus track's blocks + libopus.
#include "track.h"
#include "log.h"
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "opus.h"

#define CHUNK (1024 * 1024)            // bytes per ranged request
#define MAX_FRAME 5760                 // 120 ms at 48 kHz, the longest Opus packet

static const char *UA =
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15";

// ------------------------------------------------------------------ byte source
typedef struct {
    const char *url;
    long long clen;          // total size, -1 until known
    long long next;          // file offset of the next byte to fetch
    char *buf;
    size_t len, pos;         // bytes in buf, read position
    int eof, error, refused;
} src;

static int src_fill(src *s) {
    if (s->clen >= 0 && s->next >= s->clen) { s->eof = 1; return -1; }
    char hdr[256];
    long long end = s->next + CHUNK - 1;
    if (s->clen >= 0 && end >= s->clen) end = s->clen - 1;
    snprintf(hdr, sizeof hdr, "User-Agent: %s\r\nRange: bytes=%lld-%lld\r\n", UA, s->next, end);
    for (int attempt = 1;; attempt++) {
        http_resp r;
        int st = http_request("GET", s->url, hdr, NULL, 0, &r, 20);
        if ((st == 206 || st == 200) && r.len > 0) {
            if (st == 200 && s->next > 0) {             // the server ignored Range: cut to what we want
                if ((long long)r.len <= s->next) { http_free(&r); s->eof = 1; return -1; }
                memmove(r.body, r.body + s->next, r.len - (size_t)s->next);
                r.len -= (size_t)s->next;
            }
            if (r.total >= 0) s->clen = r.total;
            else if (st == 200) s->clen = s->next + (long long)r.len;
            free(s->buf);
            s->buf = r.body;
            s->len = r.len;
            s->pos = 0;
            s->next += (long long)r.len;
            return 0;
        }
        if (st == 416) { http_free(&r); s->eof = 1; return -1; }
        LOG("download: %s (attempt %d)", st ? "HTTP error" : r.err, attempt);
        if (st) LOG("download: HTTP %d", st);
        http_free(&r);
        if (st == 403) s->refused = 1;
        if (attempt >= 3 || st == 403 || st == 404 || st == 410) { s->error = 1; return -1; }
        sleep((unsigned)attempt);
    }
}

static int src_read(src *s, void *out, size_t n) {
    unsigned char *o = out;
    while (n) {
        if (s->pos == s->len && src_fill(s)) return -1;
        size_t k = s->len - s->pos;
        if (k > n) k = n;
        memcpy(o, s->buf + s->pos, k);
        s->pos += k; o += k; n -= k;
    }
    return 0;
}

static int src_skip(src *s, unsigned long long n) {
    size_t have = s->len - s->pos;
    if (n <= have) { s->pos += (size_t)n; return 0; }
    n -= have;
    s->pos = s->len;
    s->next += (long long)n;                // never download what we skip (e.g. the Cues at the end)
    if (s->clen >= 0 && s->next > s->clen) { s->eof = 1; return -1; }
    return 0;
}

// ------------------------------------------------------------------ EBML
static int read_id(src *s, uint32_t *id) {
    unsigned char b;
    if (src_read(s, &b, 1)) return -1;
    int len = b & 0x80 ? 1 : b & 0x40 ? 2 : b & 0x20 ? 3 : b & 0x10 ? 4 : 0;
    if (!len) return -2;
    uint32_t v = b;
    for (int i = 1; i < len; i++) { if (src_read(s, &b, 1)) return -1; v = v << 8 | b; }
    *id = v;
    return 0;
}

// Element size; *unknown is set for the "unknown size" value (live / streamed masters).
static int read_size(src *s, unsigned long long *size, int *unknown) {
    unsigned char b;
    if (src_read(s, &b, 1)) return -1;
    int len = 1;
    while (len <= 8 && !(b & (0x80 >> (len - 1)))) len++;
    if (len > 8) return -2;
    unsigned long long v = b & (0xFF >> len);
    int all_ones = v == (0xFFull >> len);
    for (int i = 1; i < len; i++) {
        if (src_read(s, &b, 1)) return -1;
        v = v << 8 | b;
        if (b != 0xFF) all_ones = 0;
    }
    *size = v;
    *unknown = all_ones;
    return 0;
}

enum {
    ID_EBML = 0x1A45DFA3, ID_SEGMENT = 0x18538067, ID_TRACKS = 0x1654AE6B, ID_TRACKENTRY = 0xAE,
    ID_TRACKNUMBER = 0xD7, ID_CODECID = 0x86, ID_CODECPRIVATE = 0x63A2, ID_CLUSTER = 0x1F43B675,
    ID_SIMPLEBLOCK = 0xA3, ID_BLOCKGROUP = 0xA0, ID_BLOCK = 0xA1,
};

// ------------------------------------------------------------------ play
int track_play(const char *url, long long clen, pcm_sink sink, void *ud) {
    src s = {0};
    s.url = url;
    s.clen = clen;
    int err = 0, track_no = -1, cur_track = -1, opus_track = -1;
    int preskip = 0, channels = 2, gain = 0;
    OpusDecoder *dec = NULL;
    int16_t *pcm = malloc(sizeof(int16_t) * MAX_FRAME * 2);
    unsigned char *pkt = NULL;
    size_t pkt_cap = 0;
    int result = -1, lacing_warned = 0;
    long long packets = 0;

    for (;;) {
        uint32_t id;
        unsigned long long size;
        int unknown, r = read_id(&s, &id);
        if (r == -1) { result = s.error ? -1 : 0; break; }      // end of file: the song is over
        if (r || read_size(&s, &size, &unknown)) { result = s.error ? -1 : (packets ? 0 : -1); break; }

        switch (id) {
        case ID_SEGMENT: case ID_TRACKS: case ID_TRACKENTRY: case ID_CLUSTER: case ID_BLOCKGROUP:
            continue;                                            // masters: read their children in place
        case ID_TRACKNUMBER: {
            unsigned char b[8];
            if (size > 8 || src_read(&s, b, (size_t)size)) goto done;
            cur_track = 0;
            for (unsigned i = 0; i < size; i++) cur_track = cur_track << 8 | b[i];
            if (track_no < 0) track_no = cur_track;
            continue;
        }
        case ID_CODECID: {
            char c[32] = {0};
            if (size >= sizeof c || src_read(&s, c, (size_t)size)) goto done;
            if (!strcmp(c, "A_OPUS")) opus_track = cur_track;
            continue;
        }
        case ID_CODECPRIVATE: {
            unsigned char h[64] = {0};
            if (size > sizeof h) { if (src_skip(&s, size)) goto done; continue; }
            if (src_read(&s, h, (size_t)size)) goto done;
            if (size >= 19 && !memcmp(h, "OpusHead", 8)) {
                channels = h[9];
                preskip = h[10] | h[11] << 8;
                gain = (int16_t)(h[16] | h[17] << 8);
            }
            continue;
        }
        case ID_SIMPLEBLOCK: case ID_BLOCK: {
            if (size < 4 || size > (1u << 20)) { if (src_skip(&s, size)) goto done; continue; }
            if (size > pkt_cap) { pkt_cap = (size_t)size; pkt = realloc(pkt, pkt_cap); }
            if (src_read(&s, pkt, (size_t)size)) goto done;
            int tn = pkt[0] & 0x7F;                               // track number (1-byte vint)
            if (!(pkt[0] & 0x80)) continue;
            if (opus_track >= 0 ? tn != opus_track : tn != track_no) continue;
            if (pkt[3] & 0x06) {                                  // laced: YouTube doesn't do that
                if (!lacing_warned++) LOG("track: laced blocks are not supported");
                continue;
            }
            if (!dec) {
                dec = opus_decoder_create(TRACK_RATE, 2, &err);   // 2 channels: mono songs come out as stereo
                if (!dec) { LOG("track: opus_decoder_create: %d", err); goto done; }
                if (gain) opus_decoder_ctl(dec, OPUS_SET_GAIN(gain));
                (void)channels;
            }
            int n = opus_decode(dec, pkt + 4, (opus_int32)(size - 4), pcm, MAX_FRAME, 0);
            if (n < 0) { LOG("track: opus_decode: %s", opus_strerror(n)); continue; }
            packets++;
            int16_t *p = pcm;
            if (preskip) { int k = preskip < n ? preskip : n; preskip -= k; p += k * 2; n -= k; }
            if (n > 0 && sink(p, n, ud)) { result = 1; goto done; }
            continue;
        }
        default:
            if (id == ID_EBML || !unknown) { if (src_skip(&s, size)) { result = s.error ? -1 : 0; goto done; } }
            continue;
        }
    }
done:
    if (result == -1 && !s.error && packets > 0 && s.eof) result = 0;
    if (result == -1 && s.refused && packets == 0) result = -2;
    if (dec) opus_decoder_destroy(dec);
    free(pkt);
    free(pcm);
    free(s.buf);
    return result;
}
