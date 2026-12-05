// The radio engine.
//
//   decoder thread:  queue -> yt_player -> track_play -> PCM ring (about 12 s ahead)
//   clock thread:    every 24 ms takes 1152 frames from the ring (or silence) -> the speaker service
//   follower thread: keeps the station at the front of GTA VI's wheel and decides whether the ring should be
//                    read: while the car radio isn't on our station, the song waits and the ring carries
//                    silence, so the station is never dropped.
//
// The ring carries "marks" (where each song starts), so "now playing", the ICY title and the elapsed time change
// exactly when the listener hears the new song, not when the decoder starts on it.
#include "radio.h"
#include "log.h"
#include "cover.h"
#include "gta_game.h"
#include "homeapp.h"
#include "net.h"
#include "notify.h"
#include "skip.h"
#include "speaker.h"
#include "track.h"
#include "yt.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "layer3.h"   // shine (still used for the /listen browser stream)

#define SPP 1152                         // samples per MP3 frame (MPEG-1 layer III)
#define RING_FRAMES (TRACK_RATE * 12)
#define QMAX 1000
#define NMARKS 16
#define LQ 128                           // per listener: up to 128 MP3 chunks (~3 s) waiting
#define LQ_MAX_BYTES (BITRATE * 1000 / 8 * 2)   // at most 2 s of audio waiting, older chunks are dropped
#define BACKLOG 21                       // a new listener first gets the last ~0.5 s
#define CHUNK_MAX 2048
#define MAX_LISTENERS 8
#define STALL_S 2.0

static radio_opts g_opt;
static int g_port = 8010;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;

// ---- queue (under mu)
static yt_item q[QMAX];
static int qn, qcur;                      // qcur: the next entry the decoder plays
static unsigned gen;                      // bumped by every skip/load: stale decoder work is dropped
static char list_id[64], list_name[160];
static char last_error[200];

// ---- PCM ring (under mu)
static int16_t *ring;
static uint64_t wtot, rtot;               // frames written / read, ever
typedef struct { uint64_t at; int qidx; yt_item it; } mark;
static mark marks[NMARKS];
static int nmarks;
static mark now;                          // what the listener hears
static int have_now;
static int user_paused, listening, volume = 100;
static int popups = 1;                    // a "now playing" pop-up on the TV when a song starts in the car
static int gta = 1;                       // GTA VI: add the station and play in the car
static int car_on;                        // our station is the one the car radio is on
static int game_front = 1;                // GTA VI is the app in front (not the home screen)
static unsigned now_seq;                  // bumped when the song heard changes
static unsigned char *cover_data;         // the current song's cover (PNG), for /cover.png
static size_t cover_len;
static char cover_id[16];

// ---- listeners
typedef struct {
    int fd, icy, alive;
    int browser;                          // "Listen on this device" (/listen): plays the same audio here
    char ip[16];
    unsigned char data[LQ][CHUNK_MAX];
    int dlen[LQ];
    int head, count, bytes;
    double dropping_since;
    double connected;
    pthread_cond_t cv;
} listener;
static pthread_mutex_t lmu = PTHREAD_MUTEX_INITIALIZER;
static listener *ls[MAX_LISTENERS];
static unsigned char backlog[BACKLOG][CHUNK_MAX];
static int backlog_len[BACKLOG], backlog_head, backlog_count;
#ifdef YTR_PS5
static char ps5_ip[16] = "127.0.0.1";    // the radio runs on the same console
#else
static char ps5_ip[16];                   // the last address that tuned in (its control port is there)
#endif
static unsigned long long bytes_out;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

// ------------------------------------------------------------------ small JSON builder
typedef struct { char *b; size_t n, cap; } sb;
static void sb_add(sb *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_add(sb *s, const char *fmt, ...) {
    for (;;) {
        va_list a;
        va_start(a, fmt);
        int k = vsnprintf(s->b ? s->b + s->n : NULL, s->b ? s->cap - s->n : 0, fmt, a);
        va_end(a);
        if (k < 0) return;
        if (s->b && s->n + (size_t)k < s->cap) { s->n += (size_t)k; return; }
        s->cap = (s->cap ? s->cap * 2 : 4096) + (size_t)k;
        s->b = realloc(s->b, s->cap);
    }
}
static void sb_str(sb *s, const char *str) {
    sb_add(s, "\"");
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        if (*p == '"' || *p == '\\') sb_add(s, "\\%c", *p);
        else if (*p < 0x20) sb_add(s, "\\u%04x", *p);
        else sb_add(s, "%c", *p);
    }
    sb_add(s, "\"");
}

// ------------------------------------------------------------------ state file
static void save_state(void) {
    char path[512], tmp[520];
    snprintf(path, sizeof path, "%s/state.txt", g_opt.data_dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    pthread_mutex_lock(&mu);
    char list[64], video[16];
    int vol = volume, pop = popups, gt = gta;
    snprintf(list, sizeof list, "%s", list_id);
    snprintf(video, sizeof video, "%s", have_now ? now.it.id : (qcur < qn ? q[qcur].id : ""));
    pthread_mutex_unlock(&mu);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "list=%s\nvideo=%s\nvolume=%d\npopups=%d\ngta=%d\n", list, video, vol, pop, gt);
    fclose(f);
    rename(tmp, path);
}

// ------------------------------------------------------------------ queue changes
static void clear_ring_locked(void) {
    rtot = wtot;
    nmarks = 0;
}

// Replace the queue and start at `start` (mu not held).
static void set_queue(const yt_item *items, int n, int start, const char *list, const char *name) {
    pthread_mutex_lock(&mu);
    if (n > QMAX) n = QMAX;
    memcpy(q, items, sizeof *items * (size_t)n);
    qn = n;
    qcur = start < n ? start : 0;
    snprintf(list_id, sizeof list_id, "%s", list ? list : "");
    snprintf(list_name, sizeof list_name, "%s", name ? name : "");
    gen++;
    clear_ring_locked();
    now = (mark){rtot, qcur, q[qcur]};
    have_now = n > 0;
    now_seq++;
    user_paused = 0;
    last_error[0] = 0;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
    save_state();
}

// Skip to queue entry `target` (mu held).
static void jump_locked(int target) {
    if (target < 0) target = 0;
    if (target > qn) target = qn;
    qcur = target;
    gen++;
    clear_ring_locked();
    if (target < qn) { now = (mark){rtot, target, q[target]}; have_now = 1; now_seq++; }
    pthread_cond_broadcast(&cv);
}

void radio_next(void) {
    pthread_mutex_lock(&mu);
    if (qn) jump_locked((have_now ? now.qidx : qcur - 1) + 1);
    pthread_mutex_unlock(&mu);
    save_state();
}

void radio_prev(void) {
    pthread_mutex_lock(&mu);
    if (qn) jump_locked((have_now ? now.qidx : qcur) - 1);
    pthread_mutex_unlock(&mu);
    save_state();
}

void radio_jump(int index) {
    pthread_mutex_lock(&mu);
    if (index >= 0 && index < qn) jump_locked(index);
    pthread_mutex_unlock(&mu);
    save_state();
}

void radio_toggle(void) {
    pthread_mutex_lock(&mu);
    user_paused = !user_paused;
    pthread_mutex_unlock(&mu);
}

void radio_set_volume(int v) {
    pthread_mutex_lock(&mu);
    volume = v < 0 ? 0 : v > 100 ? 100 : v;
    pthread_mutex_unlock(&mu);
    save_state();
}

int radio_play_song(const char *video_id, char *msg, size_t mlen) {
    yt_item *items = calloc(QMAX, sizeof *items);
    char list[32], name[160] = "";
    snprintf(list, sizeof list, "RD%s", video_id);
    int n = yt_queue(video_id, list, items, QMAX, name, sizeof name);
    int start = 0;
    for (int i = 0; i < n; i++) if (!strcmp(items[i].id, video_id)) { start = i; break; }
    if (n <= 0) {                     // no mix for it: just the song
        n = 1;
        memset(items, 0, sizeof *items);
        snprintf(items[0].id, sizeof items[0].id, "%s", video_id);
        list[0] = 0;
    }
    set_queue(items, n, start, list, name[0] ? name : "Mix");
    snprintf(msg, mlen, "Playing, then %d more", n - 1 - start);
    LOG("play %s (%s, %d songs)", video_id, name[0] ? name : "mix", n);
    free(items);
    return 0;
}

int radio_load_link(const char *link, char *msg, size_t mlen) {
    char video[16], list[64];
    if (!yt_parse_link(link, video, sizeof video, list, sizeof list)) {
        snprintf(msg, mlen, "Not a YouTube link");
        return -1;
    }
    if (!list[0]) return radio_play_song(video, msg, mlen);
    yt_item *items = calloc(QMAX, sizeof *items);
    char name[160] = "";
    int n = yt_queue(video[0] ? video : NULL, list, items, QMAX, name, sizeof name);
    if (n <= 0) {
        free(items);
        if (video[0]) return radio_play_song(video, msg, mlen);
        snprintf(msg, mlen, "Couldn't load that playlist (private?)");
        return -1;
    }
    int start = 0;
    for (int i = 0; video[0] && i < n; i++) if (!strcmp(items[i].id, video)) { start = i; break; }
    set_queue(items, n, start, list, name[0] ? name : "Playlist");
    snprintf(msg, mlen, "%s: %d songs", name[0] ? name : "Playlist", n);
    LOG("load playlist %s (%s, %d songs)", list, name, n);
    free(items);
    return 0;
}

// The decoder reached the end of the queue: append more of the playlist / mix, or start over (mu not held).
static void extend_queue(unsigned g) {
    pthread_mutex_lock(&mu);
    if (!qn) { pthread_mutex_unlock(&mu); return; }
    char list[64], last[16];
    snprintf(list, sizeof list, "%s", list_id);
    snprintf(last, sizeof last, "%s", q[qn - 1].id);
    pthread_mutex_unlock(&mu);

    yt_item *items = calloc(QMAX, sizeof *items);
    char mix[32];
    if (!list[0]) { snprintf(mix, sizeof mix, "RD%s", last); snprintf(list, sizeof list, "%s", mix); }
    int n = yt_queue(last, list, items, QMAX, NULL, 0);

    pthread_mutex_lock(&mu);
    if (g == gen) {
        int added = 0;
        for (int i = 0; i < n; i++) {
            int seen = 0;
            for (int j = qn - 1; j >= 0 && j >= qn - 400; j--) if (!strcmp(q[j].id, items[i].id)) { seen = 1; break; }
            if (seen) continue;
            if (qn == QMAX) {                         // full: forget the oldest songs before the one playing
                int drop = (have_now ? now.qidx : qcur) - 20;
                if (drop < 100) break;
                memmove(q, q + drop, sizeof *q * (size_t)(qn - drop));
                qn -= drop; qcur -= drop;
                if (have_now) now.qidx -= drop;
                for (int m = 0; m < nmarks; m++) marks[m].qidx -= drop;
            }
            q[qn++] = items[i];
            added++;
        }
        if (!added) qcur = 0;                         // a playlist that ended: from the top
        else if (!list_id[0]) snprintf(list_id, sizeof list_id, "%s", list);
        LOG("queue: %d more songs%s", added, added ? "" : ", starting over");
    }
    pthread_mutex_unlock(&mu);
    free(items);
}

// ------------------------------------------------------------------ decoder thread
typedef struct {
    unsigned gen;
    skip_seg segs[SKIP_MAX];
    int nsegs;
    uint64_t pos;                        // frames of the song decoded so far
} sink_ctx;

static int ring_push(sink_ctx *c, const int16_t *pcm, int frames);

// Leaves out the parts SponsorBlock marks (promos, dialogue, intros...), then pushes the rest into the ring.
static int ring_sink(const int16_t *pcm, int frames, void *ud) {
    sink_ctx *c = ud;
    while (frames > 0) {
        int skip = 0, run = frames;
        for (int i = 0; i < c->nsegs; i++) {
            uint64_t a = (uint64_t)(c->segs[i].from * TRACK_RATE), b = (uint64_t)(c->segs[i].to * TRACK_RATE);
            if (c->pos >= a && c->pos < b) { skip = 1; run = (int)(b - c->pos < (uint64_t)frames ? b - c->pos : (uint64_t)frames); break; }
            if (a > c->pos && a - c->pos < (uint64_t)run) run = (int)(a - c->pos);
        }
        if (!skip && ring_push(c, pcm, run)) return -1;
        c->pos += (uint64_t)run;
        pcm += run * 2;
        frames -= run;
    }
    return 0;
}

static int ring_push(sink_ctx *c, const int16_t *pcm, int frames) {
    pthread_mutex_lock(&mu);
    while (frames > 0) {
        if (gen != c->gen) { pthread_mutex_unlock(&mu); return -1; }
        uint64_t space = RING_FRAMES - (wtot - rtot);
        if (!space) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            struct timespec ts = {tv.tv_sec, tv.tv_usec * 1000L + 200000000L};
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&cv, &mu, &ts);
            continue;
        }
        int k = frames < (int)space ? frames : (int)space;
        int pos = (int)(wtot % RING_FRAMES);
        int first = k < RING_FRAMES - pos ? k : RING_FRAMES - pos;
        memcpy(ring + pos * 2, pcm, sizeof(int16_t) * 2 * (size_t)first);
        if (k > first) memcpy(ring, pcm + first * 2, sizeof(int16_t) * 2 * (size_t)(k - first));
        wtot += (uint64_t)k;
        frames -= k;
        pcm += k * 2;
    }
    pthread_mutex_unlock(&mu);
    return 0;
}

static void *decoder_thread(void *arg) {
    (void)arg;
    int fails = 0;
    for (;;) {
        pthread_mutex_lock(&mu);
        while (!qn) pthread_cond_wait(&cv, &mu);
        unsigned g = gen;
        int idx = qcur;
        int need_more = idx >= qn;
        yt_item it;
        memset(&it, 0, sizeof it);
        if (!need_more) it = q[idx];
        pthread_mutex_unlock(&mu);

        if (need_more) { extend_queue(g); continue; }

        yt_stream st;
        if (yt_player(it.id, &st)) {
            LOG("can't play %s (%s): %s", it.id, it.title, st.err);
            pthread_mutex_lock(&mu);
            snprintf(last_error, sizeof last_error, "Couldn't play %s: %s", it.title[0] ? it.title : it.id, st.err);
            if (g == gen) { qcur = idx + 1; if (have_now && now.qidx == idx && wtot == rtot) now = (mark){rtot, idx + 1, idx + 1 < qn ? q[idx + 1] : it}; }
            pthread_mutex_unlock(&mu);
            if (++fails >= 4) { sleep(10); fails = 0; }
            continue;
        }
        fails = 0;
        if (!it.title[0]) snprintf(it.title, sizeof it.title, "%s", st.title);
        if (!it.artist[0]) snprintf(it.artist, sizeof it.artist, "%s", st.artist);
        if (!it.secs) it.secs = st.secs;

        pthread_mutex_lock(&mu);
        if (g != gen) { pthread_mutex_unlock(&mu); yt_stream_free(&st); continue; }
        q[idx] = it;
        if (nmarks == NMARKS) { memmove(marks, marks + 1, sizeof *marks * (NMARKS - 1)); nmarks--; }
        marks[nmarks++] = (mark){wtot, idx, it};
        if (have_now && now.qidx == idx) now.it = it;          // titles filled in by /player
        last_error[0] = 0;
        pthread_mutex_unlock(&mu);

        sink_ctx c = {0};
        c.gen = g;
        c.nsegs = skip_segments(it.id, c.segs, SKIP_MAX);
        double cut = 0;
        for (int i = 0; i < c.nsegs; i++) cut += c.segs[i].to - c.segs[i].from;
        LOG("decoding %s: %s - %s (%d s)%s", it.id, it.artist, it.title, it.secs, c.nsegs ? ", skipping:" : "");
        for (int i = 0; i < c.nsegs; i++) LOG("  skip %.1f-%.1f s", c.segs[i].from, c.segs[i].to);
        if (cut > 0 && it.secs > (int)cut) {      // the progress bar shows what's left of the song
            pthread_mutex_lock(&mu);
            for (int m = 0; m < nmarks; m++) if (marks[m].qidx == idx) marks[m].it.secs = it.secs - (int)cut;
            if (have_now && now.qidx == idx) now.it.secs = it.secs - (int)cut;
            pthread_mutex_unlock(&mu);
        }
        int r = track_play(st.url, st.clen, ring_sink, &c);
        yt_stream_free(&st);
        if (r == -2) {                         // the audio server refused this URL: new visitor id, new URL, once
            LOG("song %s: audio refused (403), trying again with a new visitor id", it.id);
            yt_new_visitor();
            if (!yt_player(it.id, &st)) {
                c.pos = 0;
                r = track_play(st.url, st.clen, ring_sink, &c);
                yt_stream_free(&st);
            }
        }
        if (r < 0) {
            LOG("song %s ended with an error", it.id);
            if (c.pos == 0 && ++fails >= 3) {  // several songs in a row: don't race through the whole queue
                pthread_mutex_lock(&mu);
                snprintf(last_error, sizeof last_error, "YouTube refused the last songs: trying again in 20 s");
                pthread_mutex_unlock(&mu);
                LOG("3 songs failed in a row: waiting 20 s");
                sleep(20);
                fails = 0;
            }
        } else fails = 0;

        pthread_mutex_lock(&mu);
        if (g == gen && r != 1) qcur = idx + 1;
        pthread_mutex_unlock(&mu);
    }
    return NULL;
}

// ------------------------------------------------------------------ listeners
static void push_chunk(listener *l, const unsigned char *d, int n) {
    // (lmu held)
    if (l->count == LQ || l->bytes + n > LQ_MAX_BYTES) {
        while (l->count && (l->count == LQ || l->bytes + n > LQ_MAX_BYTES)) {
            l->bytes -= l->dlen[l->head];
            l->head = (l->head + 1) % LQ;
            l->count--;
        }
        if (l->dropping_since == 0) l->dropping_since = now_s();
    } else if (l->bytes < LQ_MAX_BYTES / 2) {
        l->dropping_since = 0;
    }
    int slot = (l->head + l->count) % LQ;
    memcpy(l->data[slot], d, (size_t)n);
    l->dlen[slot] = n;
    l->count++;
    l->bytes += n;
    pthread_cond_signal(&l->cv);
}

static void broadcast(const unsigned char *d, int n) {
    if (n <= 0 || n > CHUNK_MAX) return;
    pthread_mutex_lock(&lmu);
    memcpy(backlog[(backlog_head + backlog_count) % BACKLOG], d, (size_t)n);
    backlog_len[(backlog_head + backlog_count) % BACKLOG] = n;
    if (backlog_count < BACKLOG) backlog_count++;
    else backlog_head = (backlog_head + 1) % BACKLOG;
    for (int i = 0; i < MAX_LISTENERS; i++) if (ls[i] && ls[i]->alive) push_chunk(ls[i], d, n);
    pthread_mutex_unlock(&lmu);
}

static int listener_listening(listener *l) {
    return l->alive && (l->dropping_since == 0 || now_s() - l->dropping_since < STALL_S);
}

// The wheel only shows ~30 characters, so the song title goes first: "Title" alone if "Title - Artist"
// wouldn't fit, since the title is what someone actually reads the wheel to find out.
static void icy_title(char *out, size_t len) {
    pthread_mutex_lock(&mu);
    if (have_now && now.it.title[0]) {
        char both[300];
        if (now.it.artist[0]) snprintf(both, sizeof both, "%s - %s", now.it.title, now.it.artist);
        else snprintf(both, sizeof both, "%s", now.it.title);
        snprintf(out, len, "%s", strlen(both) <= 30 ? both : now.it.title);
    } else snprintf(out, len, "YT Music");
    pthread_mutex_unlock(&mu);
}

static int send_all(int fd, const void *buf, size_t n) {
    const char *p = buf;
    while (n) {
#ifdef MSG_NOSIGNAL
        ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
#else
        ssize_t r = send(fd, p, n, 0);
#endif
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r; n -= (size_t)r;
    }
    return 0;
}

void radio_serve_listener(int fd, const char *ip, int icy, const char *path) {
    listener *l = calloc(1, sizeof *l);
    l->fd = fd;
    l->icy = icy;
    l->browser = !strcmp(path, "/listen");
    l->alive = 1;
    l->connected = now_s();
    snprintf(l->ip, sizeof l->ip, "%s", ip);
    pthread_cond_init(&l->cv, NULL);

    int bufsz = 32 * 1024;          // small send buffer: when the PS5 stops reading we notice in seconds
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufsz, sizeof bufsz);
    struct timeval tv = {10, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    char head[256];
    int hn = snprintf(head, sizeof head,
                      "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\nicy-name: YT Music\r\nicy-br: %d\r\n"
                      "Cache-Control: no-cache\r\n%s\r\n", BITRATE, icy ? "icy-metaint: 16000\r\n" : "");
    if (send_all(fd, head, (size_t)hn)) { free(l); return; }

    pthread_mutex_lock(&lmu);
    int slot = -1;
    for (int i = 0; i < MAX_LISTENERS; i++) if (!ls[i]) { slot = i; break; }
    if (slot < 0) { pthread_mutex_unlock(&lmu); LOG("too many listeners: %s refused", ip); free(l); return; }
    ls[slot] = l;
    snprintf(ps5_ip, sizeof ps5_ip, "%s", ip);
    for (int i = 0; i < backlog_count; i++) {
        int b = (backlog_head + i) % BACKLOG;
        push_chunk(l, backlog[b], backlog_len[b]);
    }
    pthread_mutex_unlock(&lmu);
    LOG("%s tuned in: %s", ip, path);

    unsigned char chunk[CHUNK_MAX];
    char sent_title[300] = "";
    int since_meta = 0;
    for (;;) {
        pthread_mutex_lock(&lmu);
        while (!l->count) {
            struct timeval now_tv;
            gettimeofday(&now_tv, NULL);
            struct timespec ts = {now_tv.tv_sec + 1, now_tv.tv_usec * 1000L};
            pthread_cond_timedwait(&l->cv, &lmu, &ts);
        }
        int n = l->dlen[l->head];
        memcpy(chunk, l->data[l->head], (size_t)n);
        l->head = (l->head + 1) % LQ;
        l->count--;
        l->bytes -= n;
        pthread_mutex_unlock(&lmu);

        int bad = 0;
        if (!icy) bad = send_all(fd, chunk, (size_t)n);
        else {
            int off = 0;
            while (off < n && !bad) {
                int k = n - off < METAINT - since_meta ? n - off : METAINT - since_meta;
                bad = send_all(fd, chunk + off, (size_t)k);
                off += k;
                since_meta += k;
                if (since_meta == METAINT && !bad) {
                    since_meta = 0;
                    char t[300], meta[1 + 255 * 16];
                    icy_title(t, sizeof t);
                    if (!strcmp(t, sent_title)) { meta[0] = 0; bad = send_all(fd, meta, 1); continue; }
                    snprintf(sent_title, sizeof sent_title, "%s", t);
                    // The wheel cuts the title at the first ': use a typographic apostrophe instead
                    char text[600];
                    size_t tn = (size_t)snprintf(text, sizeof text, "StreamTitle='");
                    for (const char *p = t; *p && tn < sizeof text - 8; p++) {
                        if (*p == '\'') { memcpy(text + tn, "\xE2\x80\x99", 3); tn += 3; }
                        else text[tn++] = *p;
                    }
                    memcpy(text + tn, "';", 2); tn += 2;
                    if (tn > 255 * 16) tn = 255 * 16;
                    int blocks = (int)((tn + 15) / 16);
                    meta[0] = (char)blocks;
                    memcpy(meta + 1, text, tn);
                    memset(meta + 1 + tn, 0, (size_t)blocks * 16 - tn);
                    bad = send_all(fd, meta, 1 + (size_t)blocks * 16);
                }
            }
        }
        if (bad) break;
        bytes_out += (unsigned long long)n;
    }

    pthread_mutex_lock(&lmu);
    l->alive = 0;
    for (int i = 0; i < MAX_LISTENERS; i++) if (ls[i] == l) ls[i] = NULL;
    pthread_mutex_unlock(&lmu);
    LOG("%s disconnected after %.0f s", ip, now_s() - l->connected);
    pthread_cond_destroy(&l->cv);
    free(l);
}

// ------------------------------------------------------------------ clock thread: ring -> the speaker
static void *clock_thread(void *arg) {
    (void)arg;
    // The fused build decodes once and sends PCM straight to the speaker service in
    // SceShellUI. No MP3 encoder, no HTTP stream, no second decode.
    if (!speaker_alive(1000)) {
        LOG("clock: speaker service is not answering on UDP 9110");
        // Keep going: it may be injected a moment later, and the ring must still
        // advance so the song markers stay honest.
    }

    int16_t *pcm = calloc(PCM_FRAMES * 2, sizeof *pcm);
    if (!pcm) return NULL;
    int last_vol = -1, last_paused = -1;

    // The phone/browser "listen" stream still speaks MP3; it is encoded only while
    // someone is actually listening, so the fused path never pays for it.
    shine_t enc = NULL;
    int spp = PCM_FRAMES;
    unsigned char *mp3buf = NULL;

    double next = now_s();
    for (;;) {
        pthread_mutex_lock(&mu);
        int paused = user_paused || (g_opt.follow && !listening);
        uint64_t avail = wtot - rtot;
        int take = paused ? 0 : (avail < (uint64_t)PCM_FRAMES ? (int)avail : PCM_FRAMES);
        for (int i = 0; i < take; i++) {
            int pos = (int)((rtot + (uint64_t)i) % RING_FRAMES);
            pcm[i * 2] = ring[pos * 2];
            pcm[i * 2 + 1] = ring[pos * 2 + 1];
        }
        rtot += (uint64_t)take;
        while (nmarks && marks[0].at < rtot) {
            now = marks[0];
            have_now = 1;
            now_seq++;
            pthread_cond_broadcast(&cv);
            memmove(marks, marks + 1, sizeof *marks * (size_t)(nmarks - 1));
            nmarks--;
        }
        int vol = volume;
        if (take) pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mu);

        // The service applies the volume itself, which keeps the samples intact.
        if (vol != last_vol) { speaker_set_volume(vol); last_vol = vol; }
        if (paused != last_paused) { speaker_pause(paused); last_paused = paused; }

        if (take) {
            memset(pcm + take * 2, 0, sizeof *pcm * (size_t)(PCM_FRAMES - take) * 2);
            speaker_write(pcm, PCM_FRAMES);

            // Someone on the phone? Encode this pass for them.
            pthread_mutex_lock(&lmu);
            int someone = 0;
            for (int i = 0; i < MAX_LISTENERS; i++) if (ls[i] && ls[i]->alive) { someone = 1; break; }
            pthread_mutex_unlock(&lmu);
            if (someone) {
                if (!enc) {
                    shine_config_t cfg;
                    shine_set_config_mpeg_defaults(&cfg.mpeg);
                    cfg.wave.channels = PCM_STEREO;
                    cfg.wave.samplerate = TRACK_RATE;
                    cfg.mpeg.mode = STEREO;
                    cfg.mpeg.bitr = BITRATE;
                    enc = shine_initialise(&cfg);
                    if (enc) spp = shine_samples_per_pass(enc);
                    mp3buf = calloc((size_t)spp * 2, sizeof *mp3buf);
                }
                if (enc && mp3buf) {
                    int n = spp < PCM_FRAMES ? spp : PCM_FRAMES;
                    memcpy(mp3buf, pcm, (size_t)n * 4);
                    int written = 0;
                    unsigned char *mp3 = shine_encode_buffer_interleaved(enc, (int16_t *)mp3buf, &written);
                    if (mp3 && written > 0) broadcast(mp3, written);
                }
            }
        }

        next += (double)PCM_FRAMES / TRACK_RATE;
        double wait = next - now_s();
        if (wait < -1.0) next = now_s();                 // fell far behind (the machine slept): don't burst
        else if (wait > 0) usleep((useconds_t)(wait * 1e6));
    }
    return NULL;
}

// ------------------------------------------------------------------ control + follower
int radio_ps5_cmd(const char *cmd, char *reply, size_t rlen) {
    char ip[16];
    pthread_mutex_lock(&lmu);
    snprintf(ip, sizeof ip, "%s", ps5_ip);
    pthread_mutex_unlock(&lmu);
    if (!ip[0]) return -1;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)g_opt.ctl_port);
    sa.sin_addr.s_addr = inet_addr(ip);
    int rc = sendto(s, cmd, strlen(cmd), 0, (struct sockaddr *)&sa, sizeof sa) < 0 ? -1 : 0;
    if (!rc && reply) {
        struct timeval tv = {0, 600000};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        ssize_t n = recv(s, reply, rlen - 1, 0);
        if (n < 0) rc = -1;
        else reply[n] = 0;
    }
    close(s);
    return rc;
}

#ifdef YTR_PS5
// Which app has focus. The signature is undocumented; the buffer is the 1st argument and its first
// int32 is the focused app id (verified on FW 11.60 with a probe: the game's id while playing, the
// system UI's id on the PS5 menu). The 2nd argument gets a spare buffer in case a firmware uses it.
int sceSystemServiceGetAppFocusedAppStatus(void *out, void *spare);
int sceSystemServiceGetAppIdOfRunningBigApp(void);
// Is the game (the "big app") in front? Compares the focused app id against the running big app's id
// rather than reading one status byte, so it also covers "another app in front".
// Returns 1 = game in front, 0 = home screen / menu / other app, -1 = can't tell.
static int game_in_front(void) {
    static int last = -2;
    static unsigned char b1[1024] __attribute__((aligned(16))), b2[1024] __attribute__((aligned(16)));
    int app = sceSystemServiceGetAppIdOfRunningBigApp();
    if (app <= 0) return 0;                       // no game running at all
    memset(b1, 0, sizeof b1);
    memset(b2, 0, sizeof b2);
    if (sceSystemServiceGetAppFocusedAppStatus(b1, b2)) return -1;
    int focused = 0;
    memcpy(&focused, b1, sizeof focused);
    int front = (focused == app) ? 1 : 0;
    if (front != last) {
        LOG("focus: %s (focused 0x%x, game 0x%x)", front ? "game in front" : "home screen / other app",
            (unsigned)focused, (unsigned)app);
        last = front;
    }
    return front;
}
#else
static int game_in_front(void) { return 1; }
#endif

static void *follower_thread(void *arg) {
    (void)arg;
    double quiet_since = 0;
    int car = 0;
    int game_ok = 0, co = 0;
    for (unsigned tick = 0;; tick++) {
        // In the fused build the game itself says whether our station is the one
        // playing: the game is asked directly, no status query over UDP.
        if (!game_ok) {
            if (gta_attach() == 0) {
                if (!gta_add_station() && gta_install() > 0) {
                    game_ok = 1;
                    co = gta_coexist_info();
                    LOG("gta: attached (coexist 0x%x)", co);
                } else {
                    LOG("gta: attached but the station/caves are not usable");
                }
            }
            pthread_mutex_lock(&mu);
            int want = gta;
            pthread_mutex_unlock(&mu);
            if (!want) game_ok = 0;
        } else if (tick % 8 == 0) {          // the game restarted or was closed
            if (gta_is_custom() < 0) {
                LOG("gta: lost the game, will re-attach");
                gta_uninstall();
                game_ok = 0;
                car = 0;
            }
        }

        int browser = 0;
        pthread_mutex_lock(&lmu);
        for (int i = 0; i < MAX_LISTENERS; i++) {
            if (!ls[i] || !ls[i]->alive) continue;
            if (ls[i]->browser && listener_listening(ls[i])) browser = 1;
        }
        pthread_mutex_unlock(&lmu);

        if (game_ok) {
            int c = gta_is_custom();
            if (c >= 0) car = c;
            if (tick % 16 == 0) {            // every 4 s: the wheel rebuilds the list
                if (gta_check_readd()) {
                    LOG("gta: station dropped from the wheel, re-adding");
                    gta_add_station();
                }
            }
            if (car) {
                int pad = gta_poll_pad();
                if (pad > 0) radio_next();
                else if (pad < 0) radio_prev();
            }
        }

        pthread_mutex_lock(&mu);
        int want_gta = gta;
        pthread_mutex_unlock(&mu);
        if (!want_gta) car = 0;
        // Two independent reasons the game's own audio should be silent, both read only:
        //   paused  - the pause menu or the map is open (the game stops, so its radio stops);
        //   away    - the game is not the focused app (home screen, another app in front).
        // `front` is -1 when the system call cannot tell; that never pauses, because a wrong
        // pause is worse than a song that keeps playing for a moment.
        int paused = 0, front = 1;
        if (game_ok) {
            int p = gta_game_paused();
            if (p > 0) paused = 1;
        }
        if (want_gta) {
            int f = game_in_front();
            if (f >= 0) front = f;
        }
        int away = front == 0;
        int on = (car && !paused && !away) || browser;
        pthread_mutex_lock(&mu);
        game_front = front;
        int was = listening, car_was = car_on;
        car_on = car;
        if (on) { listening = 1; quiet_since = 0; }
        else if (was) {
            if (!quiet_since) quiet_since = now_s();
            if (now_s() - quiet_since > 1.0) listening = 0;
        }
        int changed = was != listening || car_was != car_on;
        int is = listening;
        if (changed) pthread_cond_broadcast(&cv);      // (the pop-up thread waits for the car to listen)
        pthread_mutex_unlock(&mu);
        if (was != is) {
            if (is) LOG("listening (%s): play", browser && !car ? "browser" : "car");
            else if (paused) LOG("game paused (pause menu / map): pause");
            else if (away) LOG("home screen or another app in front: pause");
            else LOG("nobody listening: pause");
        }
        usleep(250000);
    }
    return NULL;
}

int radio_set_gta(int on, char *msg, size_t mlen) {
    pthread_mutex_lock(&mu);
    gta = !!on;
    pthread_mutex_unlock(&mu);
    save_state();
    if (!on) { snprintf(msg, mlen, "GTA VI off: won't attach to the game"); return 0; }
    // The fused build attaches to the game itself; the follower thread does it (and
    // retries) as soon as this flag is on, so there is nothing to launch here.
#ifdef YTR_PS5
    if (gta_attach() == 0) snprintf(msg, mlen, "GTA VI found, station will be added");
    else snprintf(msg, mlen, "GTA VI not running: will attach when it starts");
#else
    snprintf(msg, mlen, "host build: no game to attach to");
#endif
    return 0;
}

void radio_set_popups(int on) {
    pthread_mutex_lock(&mu);
    popups = !!on;
    pthread_mutex_unlock(&mu);
    save_state();
}

unsigned char *radio_cover(size_t *len) {
    pthread_mutex_lock(&mu);
    unsigned char *c = NULL;
    if (cover_data && have_now && !strcmp(cover_id, now.it.id)) {
        c = malloc(cover_len);
        memcpy(c, cover_data, cover_len);
        *len = cover_len;
    }
    pthread_mutex_unlock(&mu);
    return c;
}

// When a new song starts in the car: its cover (saved as cover.png) and a "now playing" pop-up.
static void *popup_thread(void *arg) {
    (void)arg;
    unsigned seen = 0;
    char path[512];
    snprintf(path, sizeof path, "%s/cover.png", g_opt.data_dir);
    for (;;) {
        pthread_mutex_lock(&mu);
        while (now_seq == seen || !car_on) pthread_cond_wait(&cv, &mu);
        seen = now_seq;
        yt_item it = now.it;
        int pop = popups;
        pthread_mutex_unlock(&mu);
        usleep(300000);                                    // a quick skip: only pop up for the song that stays
        pthread_mutex_lock(&mu);
        int changed = now_seq != seen;
        pthread_mutex_unlock(&mu);
        if (changed) continue;

        size_t len = 0;
        unsigned char *png = cover_png(it.id, &len);
        // The wheel icon is a separate, smaller copy: 128x128 RGBA, which is the
        // format the station's icon image uses. Written once per song change; the
        // game shows new pixels at once, even with the wheel open.
        unsigned char *rgba = cover_rgba128(it.id);
        if (rgba) {
            int r = gta_set_icon(rgba);
            if (r == 1) LOG("cover: thumbnail in the wheel icon (%s)", it.id);
            else if (r == 0) LOG("cover: wheel icon not drawn yet, thumbnail will follow");
            else LOG("cover: wheel thumbnail failed (%d)", r);
            free(rgba);
        }
        int saved = 0;
        if (png) {
            char tmp[520];
            snprintf(tmp, sizeof tmp, "%s.tmp", path);
            FILE *f = fopen(tmp, "wb");
            if (f) { saved = fwrite(png, 1, len, f) == len; fclose(f); if (saved) rename(tmp, path); }
            pthread_mutex_lock(&mu);
            free(cover_data);
            cover_data = png;
            cover_len = len;
            snprintf(cover_id, sizeof cover_id, "%s", it.id);
            pthread_mutex_unlock(&mu);
        }
        // the system draws pop-ups itself and can't read our files: it fetches the picture from our server
        // (?v= makes each song's cover a new address, so it isn't shown the previous one)
        // the pop-up's own icon field never got fetched when pointed at our http://127.0.0.1 server (only
        // the old player's own request for cover.png ever showed up in the log) - trying YouTube's public https
        // thumbnail directly instead, since that is the ordinary case for a system image fetcher
        char url[160];
        if (png) snprintf(url, sizeof url, "https://i.ytimg.com/vi/%s/hqdefault.jpg", it.id);
        else snprintf(url, sizeof url, "http://127.0.0.1:%d/icon.png", g_port);   // no thumbnail: YT Radio's icon
        if (pop) notify_song(url, it.title, it.artist);
    }
    return NULL;
}

// ------------------------------------------------------------------ JSON
char *radio_now_json(void) {
    sb s = {0};
    pthread_mutex_lock(&mu);
    double elapsed = have_now && rtot >= now.at ? (double)(rtot - now.at) / TRACK_RATE : 0;
    int paused = user_paused || (g_opt.follow && !listening);
    sb_add(&s, "{\"id\":");
    sb_str(&s, have_now ? now.it.id : "");
    sb_add(&s, ",\"title\":");
    sb_str(&s, have_now ? now.it.title : "");
    sb_add(&s, ",\"artist\":");
    sb_str(&s, have_now ? now.it.artist : "");
    sb_add(&s, ",\"duration\":%d,\"elapsed\":%.1f,\"paused\":%s,\"user_paused\":%s,\"on_air\":%s,"
           "\"volume\":%d,\"popups\":%s,\"gta\":%s,\"car\":%s,\"game_front\":%s,\"index\":%d,\"count\":%d,\"buffered\":%.1f,\"list\":",
           have_now ? now.it.secs : 0, elapsed, paused ? "true" : "false", user_paused ? "true" : "false",
           listening ? "true" : "false", volume, popups ? "true" : "false", gta ? "true" : "false", car_on ? "true" : "false",
           game_front == 1 ? "true" : game_front == 0 ? "false" : "null", have_now ? now.qidx : -1, qn, (double)(wtot - rtot) / TRACK_RATE);
    sb_str(&s, list_name);
    sb_add(&s, ",\"error\":");
    sb_str(&s, last_error);
    // a window of the queue around the song playing
    int from = have_now ? now.qidx - 3 : 0;
    if (from < 0) from = 0;
    int to = from + 40 < qn ? from + 40 : qn;
    sb_add(&s, ",\"q0\":%d,\"queue\":[", from);
    for (int i = from; i < to; i++) {
        sb_add(&s, "%s{\"id\":", i > from ? "," : "");
        sb_str(&s, q[i].id);
        sb_add(&s, ",\"title\":");
        sb_str(&s, q[i].title);
        sb_add(&s, ",\"artist\":");
        sb_str(&s, q[i].artist);
        sb_add(&s, ",\"secs\":%d}", q[i].secs);
    }
    sb_add(&s, "]");
    pthread_mutex_unlock(&mu);
    pthread_mutex_lock(&lmu);
    sb_add(&s, ",\"ps5\":%s}", ps5_ip[0] ? "true" : "false");
    pthread_mutex_unlock(&lmu);
    return s.b;
}

char *radio_status_json(void) {
    sb s = {0};
    char ip[16];
    net_lan_ip(ip, sizeof ip);
    pthread_mutex_lock(&lmu);
    sb_add(&s, "{\n \"listeners\": [");
    int first = 1;
    for (int i = 0; i < MAX_LISTENERS; i++) {
        if (!ls[i]) continue;
        sb_add(&s, "%s{\"ip\": \"%s\", \"listening\": %s, \"queued_bytes\": %d}", first ? "" : ", ", ls[i]->ip,
               listener_listening(ls[i]) ? "true" : "false", ls[i]->bytes);
        first = 0;
    }
    sb_add(&s, "],\n \"mp3_bytes_out\": %llu,\n \"ip\": \"%s\",\n", bytes_out, ip);
    pthread_mutex_unlock(&lmu);
    char *n = radio_now_json();
    sb_add(&s, " \"now\": %s,\n \"follow\": %s\n}\n", n, g_opt.follow ? "true" : "false");
    free(n);
    return s.b;
}

// ------------------------------------------------------------------ start
static void start_thread(void *(*fn)(void *)) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 2u << 20);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    pthread_create(&t, &a, fn, NULL);
    pthread_attr_destroy(&a);
}

static void *restore_thread(void *arg) {
    (void)arg;
    char path[512], line[256], list[64] = "", video[16] = "";
    snprintf(path, sizeof path, "%s/state.txt", g_opt.data_dir);
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "list=", 5)) snprintf(list, sizeof list, "%s", line + 5);
        else if (!strncmp(line, "video=", 6)) snprintf(video, sizeof video, "%s", line + 6);
        else if (!strncmp(line, "volume=", 7)) { pthread_mutex_lock(&mu); volume = atoi(line + 7); pthread_mutex_unlock(&mu); }
        else if (!strncmp(line, "popups=", 7)) { pthread_mutex_lock(&mu); popups = atoi(line + 7); pthread_mutex_unlock(&mu); }
        else if (!strncmp(line, "gta=", 4)) { pthread_mutex_lock(&mu); gta = atoi(line + 4); pthread_mutex_unlock(&mu); }
    }
    if (f) fclose(f);
    char msg[200], link[160];
    // The fused build does not launch anything: the radio lives in this payload, and the
    // follower thread attaches to GTA VI directly (see gta_attach). There is no
    // second payload to launch any more.
    if (list[0]) {
        snprintf(link, sizeof link, "https://www.youtube.com/watch?v=%s&list=%s", video, list);
        if (!video[0]) snprintf(link, sizeof link, "https://www.youtube.com/playlist?list=%s", list);
        if (radio_load_link(link, msg, sizeof msg)) LOG("restore: %s", msg);
    } else if (video[0]) radio_play_song(video, msg, sizeof msg);
    if (list[0] || video[0]) LOG("restored the last queue (%s %s)", list, video);
    return NULL;
}

void radio_start(const radio_opts *o) {
    g_opt = *o;
    if (o->port) g_port = o->port;
    ring = calloc((size_t)RING_FRAMES * 2, sizeof *ring);
    start_thread(clock_thread);
    start_thread(decoder_thread);
    start_thread(follower_thread);
    start_thread(restore_thread);
    start_thread(popup_thread);
}
