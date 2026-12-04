// YouTube InnerTube: /next (queues), /search and /player (audio URLs).
//
// /player is asked as the VISIONOS client first: it answers without cookies or a PO token and gives plain per-format
// URLs (no signature to decipher). The TV client is the fallback. Queues and search use the WEB client.
#include "yt.h"
#include "log.h"
#include "net.h"

#include <ctype.h>
#include <strings.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "yyjson.h"

#define API "https://www.youtube.com/youtubei/v1/"

static const char *UA_SAFARI =
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15";

static const char *CTX_WEB = "{\"client\":{\"clientName\":\"WEB\",\"clientVersion\":\"2.20260114.08.00\",\"hl\":\"en\",\"gl\":\"US\"}}";

typedef struct { const char *name, *ctx, *ua; } player_client;
static const player_client PLAYER_CLIENTS[] = {
    {"VISIONOS",
     "{\"client\":{\"clientName\":\"VISIONOS\",\"clientVersion\":\"1.02\",\"hl\":\"en\",\"gl\":\"US\","
     "\"deviceMake\":\"Apple\",\"deviceModel\":\"RealityDevice17,1\",\"osName\":\"visionOS\",\"osVersion\":\"26.5.23O471\","
     "\"userAgent\":\"Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15\"}}",
     NULL},
};

// ------------------------------------------------------------------ visitor id
// YouTube treats requests without a visitor id as a bot for most songs. We keep the one it hands out
// (responseContext.visitorData) and send it back with every request, like its own apps do.
static pthread_mutex_t g_vmu = PTHREAD_MUTEX_INITIALIZER;
static char g_visitor[256];

static void visitor_get(char *out, size_t len) {
    pthread_mutex_lock(&g_vmu);
    snprintf(out, len, "%s", g_visitor);
    pthread_mutex_unlock(&g_vmu);
}

static void visitor_keep(yyjson_doc *d) {
    const char *v = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(d), "responseContext"), "visitorData"));
    if (!v || !*v || strlen(v) >= sizeof g_visitor) return;
    pthread_mutex_lock(&g_vmu);
    if (strcmp(g_visitor, v)) snprintf(g_visitor, sizeof g_visitor, "%s", v);
    pthread_mutex_unlock(&g_vmu);
}

// ------------------------------------------------------------------ helpers
// JSON string (with quotes) of s into out.
static void json_str(char *out, size_t cap, const char *s) {
    size_t n = 0;
    if (cap < 3) { if (cap) out[0] = 0; return; }
    out[n++] = '"';
    for (const unsigned char *p = (const unsigned char *)s; *p && n + 8 < cap; p++) {
        if (*p == '"' || *p == '\\') { out[n++] = '\\'; out[n++] = (char)*p; }
        else if (*p < 0x20) n += (size_t)snprintf(out + n, cap - n, "\\u%04x", *p);
        else out[n++] = (char)*p;
    }
    out[n++] = '"';
    out[n] = 0;
}

// body must start with {"context":{"client":{ : the visitor id is added inside "client".
static yyjson_doc *post(const char *endpoint, const char *ua, const char *body, char *err, size_t errlen) {
    char url[256], hdr[1024], vis[256];
    visitor_get(vis, sizeof vis);
    snprintf(url, sizeof url, API "%s?prettyPrint=false", endpoint);
    int hn = snprintf(hdr, sizeof hdr,
                      "Content-Type: application/json\r\nUser-Agent: %s\r\nCookie: SOCS=CAI\r\n"
                      "Origin: https://www.youtube.com\r\n", ua);
    char *full = NULL;
    const char *prefix = "{\"context\":{\"client\":{";
    size_t pl = strlen(prefix);
    if (vis[0] && !strncmp(body, prefix, pl)) {
        snprintf(hdr + hn, sizeof hdr - (size_t)hn, "X-Goog-Visitor-Id: %s\r\n", vis);
        size_t n = strlen(body) + strlen(vis) + 32;
        full = malloc(n);
        snprintf(full, n, "%s\"visitorData\":\"%s\",%s", prefix, vis, body + pl);
        body = full;
    }
    http_resp r;
    int st = http_request("POST", url, hdr, body, strlen(body), &r, 20);
    free(full);
    if (st != 200) {
        snprintf(err, errlen, "%s: %s", endpoint, st ? "" : r.err);
        if (st) snprintf(err, errlen, "%s: HTTP %d", endpoint, st);
        http_free(&r);
        return NULL;
    }
    yyjson_doc *d = yyjson_read(r.body, r.len, 0);
    http_free(&r);
    if (!d) snprintf(err, errlen, "%s: bad JSON", endpoint);
    else visitor_keep(d);
    return d;
}

// "Text" objects: {"simpleText": "..."} or {"runs": [{"text": "..."}, ...]}.
static void text_of(yyjson_val *t, char *out, size_t cap) {
    out[0] = 0;
    if (!t) return;
    if (yyjson_is_str(t)) { snprintf(out, cap, "%s", yyjson_get_str(t)); return; }
    const char *s = yyjson_get_str(yyjson_obj_get(t, "simpleText"));
    if (s) { snprintf(out, cap, "%s", s); return; }
    yyjson_val *runs = yyjson_obj_get(t, "runs");
    size_t i, max, n = 0;
    yyjson_val *run;
    yyjson_arr_foreach(runs, i, max, run) {
        const char *x = yyjson_get_str(yyjson_obj_get(run, "text"));
        if (x && n < cap - 1) n += (size_t)snprintf(out + n, cap - n, "%s", x);
        if (n >= cap) n = cap - 1;
    }
}

// Trims a YouTube video title down to just the song name: cuts the credits/feature list many Indian film-song
// uploads append after "|" or "-", and strips common "(Official Video)"-style suffixes. Shown on GTA6-FM's wheel,
// which only has room for ~30 characters, so this matters more than it would for a screen.
static void clean_title(char *t) {
    static const char *cuts[] = {" | ", "|"};               // "Song Name | Artist, Artist, Artist" -> "Song Name"
    for (size_t i = 0; i < sizeof cuts / sizeof *cuts; i++) {
        char *p = strstr(t, cuts[i]);
        if (p && p != t) { *p = 0; break; }
    }
    static const char *suffixes[] = {
        "(Official Video)", "(Official Music Video)", "(Official Audio)", "(Official Lyric Video)",
        "(Official Lyrical)", "[Official Video]", "[Official Music Video]", "(Lyric Video)", "(Lyrical Video)",
        "(Lyrical)", "(Full Video)", "(Full Song)", "(Video Song)", "(Video)", "(Audio)", "| Official Video",
    };
    for (size_t i = 0; i < sizeof suffixes / sizeof *suffixes; i++) {
        char *p = strcasestr(t, suffixes[i]);
        if (p && p != t) { *p = 0; break; }
    }
    size_t n = strlen(t);                                    // trailing " -", " :", spaces left over from a cut
    while (n && (t[n - 1] == ' ' || t[n - 1] == '-' || t[n - 1] == ':' || t[n - 1] == '|')) t[--n] = 0;
}

static int parse_clock(const char *s) {       // "3:34", "1:02:03"
    int secs = 0, part = 0, any = 0;
    for (; *s; s++) {
        if (isdigit((unsigned char)*s)) { part = part * 10 + (*s - '0'); any = 1; }
        else if (*s == ':') { secs = secs * 60 + part; part = 0; }
        else if (!isspace((unsigned char)*s)) break;
    }
    return any ? secs * 60 + part : 0;
}

// Calls fn for every value stored under `key` anywhere in the tree.
typedef void (*walk_fn)(yyjson_val *v, void *ud);
static void walk(yyjson_val *v, const char *key, walk_fn fn, void *ud, int depth) {
    if (depth > 64) return;
    if (yyjson_is_obj(v)) {
        size_t i, max;
        yyjson_val *k, *val;
        yyjson_obj_foreach(v, i, max, k, val) {
            if (!strcmp(yyjson_get_str(k), key)) fn(val, ud);
            if (yyjson_is_ctn(val)) walk(val, key, fn, ud, depth + 1);
        }
    } else if (yyjson_is_arr(v)) {
        size_t i, max;
        yyjson_val *val;
        yyjson_arr_foreach(v, i, max, val) if (yyjson_is_ctn(val)) walk(val, key, fn, ud, depth + 1);
    }
}

typedef struct { yt_item *out; int n, max; int filter; } collect;

static void add_video(yyjson_val *r, void *ud) {
    collect *c = ud;
    if (c->n >= c->max) return;
    const char *id = yyjson_get_str(yyjson_obj_get(r, "videoId"));
    if (!id || strlen(id) != 11) return;
    for (int i = 0; i < c->n; i++) if (!strcmp(c->out[i].id, id)) return;    // the queue repeats the current one
    yt_item *it = &c->out[c->n];
    memset(it, 0, sizeof *it);
    snprintf(it->id, sizeof it->id, "%s", id);
    text_of(yyjson_obj_get(r, "title"), it->title, sizeof it->title);
    clean_title(it->title);
    yyjson_val *by = yyjson_obj_get(r, "shortBylineText");
    if (!by) by = yyjson_obj_get(r, "ownerText");
    text_of(by, it->artist, sizeof it->artist);
    char *more = strstr(it->artist, " and ");          // "Saregama Music and 2 more" -> "Saregama Music"
    if (more && strstr(more, " more") && more[5] >= '0' && more[5] <= '9') *more = 0;
    char len[32];
    text_of(yyjson_obj_get(r, "lengthText"), len, sizeof len);
    it->secs = parse_clock(len);
    if (c->filter && (it->secs == 0 || it->secs > 20 * 60)) return;            // live, or a long mix video
    if (!it->title[0]) return;
    c->n++;
}

static void find_playlist_title(yyjson_val *v, void *ud) {
    char **t = ud;
    const char *s = yyjson_get_str(yyjson_obj_get(v, "title"));
    if (s && !**t) snprintf(*t, 160, "%s", s);
}

// ------------------------------------------------------------------ API
int yt_queue(const char *video_id, const char *playlist_id, yt_item *out, int max, char *title, size_t tlen) {
    char body[1024], v[64] = "", l[128] = "";
    if (video_id && *video_id) { json_str(v, sizeof v, video_id); }
    if (playlist_id && *playlist_id) { json_str(l, sizeof l, playlist_id); }
    snprintf(body, sizeof body, "{\"context\":%s%s%s%s%s}", CTX_WEB,
             v[0] ? ",\"videoId\":" : "", v, l[0] ? ",\"playlistId\":" : "", l);
    char err[160];
    yyjson_doc *d = post("next", UA_SAFARI, body, err, sizeof err);
    if (!d) { LOG("queue: %s", err); return -1; }
    collect c = {out, 0, max, 0};
    walk(yyjson_doc_get_root(d), "playlistPanelVideoRenderer", add_video, &c, 0);
    if (title && tlen) {
        char t[160] = "";
        char *tp = t;
        walk(yyjson_obj_get(yyjson_doc_get_root(d), "contents"), "playlist", find_playlist_title, &tp, 0);
        snprintf(title, tlen, "%s", t);
    }
    yyjson_doc_free(d);
    return c.n;
}

int yt_search(const char *q, yt_item *out, int max) {
    char qs[600], body[1024];
    json_str(qs, sizeof qs, q);
    snprintf(body, sizeof body, "{\"context\":%s,\"query\":%s,\"params\":\"EgIQAQ%%3D%%3D\"}", CTX_WEB, qs);
    char err[160];
    yyjson_doc *d = post("search", UA_SAFARI, body, err, sizeof err);
    if (!d) { LOG("search: %s", err); return -1; }
    collect c = {out, 0, max, 1};
    walk(yyjson_doc_get_root(d), "videoRenderer", add_video, &c, 0);
    yyjson_doc_free(d);
    return c.n;
}

void yt_new_visitor(void) {
    pthread_mutex_lock(&g_vmu);
    g_visitor[0] = 0;
    pthread_mutex_unlock(&g_vmu);
    LOG("visitor id: getting a new one");
}

static void ensure_visitor(void) {
    char vis[8];
    visitor_get(vis, sizeof vis);
    if (vis[0]) return;
    char err[160], body[512];
    snprintf(body, sizeof body, "{\"context\":%s,\"browseId\":\"FEwhat_to_watch\"}", CTX_WEB);
    yyjson_doc *d = post("browse", UA_SAFARI, body, err, sizeof err);
    if (d) yyjson_doc_free(d);
    else LOG("visitor id: %s", err);
}

int yt_player(const char *video_id, yt_stream *out) {
    memset(out, 0, sizeof *out);
    out->clen = -1;
    ensure_visitor();
    char v[64], body[1536];
    json_str(v, sizeof v, video_id);
    for (int attempt = 0; attempt < 2; attempt++) {
        const player_client *pc = &PLAYER_CLIENTS[0];
        if (attempt) { yt_new_visitor(); ensure_visitor(); }
        snprintf(body, sizeof body, "{\"context\":%s,\"videoId\":%s,\"contentCheckOk\":true,\"racyCheckOk\":true}",
                 pc->ctx, v);
        yyjson_doc *d = post("player", UA_SAFARI, body, out->err, sizeof out->err);
        if (!d) continue;
        yyjson_val *root = yyjson_doc_get_root(d);
        yyjson_val *ps = yyjson_obj_get(root, "playabilityStatus");
        const char *status = yyjson_get_str(yyjson_obj_get(ps, "status"));
        if (!status || strcmp(status, "OK")) {
            const char *why = yyjson_get_str(yyjson_obj_get(ps, "reason"));
            snprintf(out->err, sizeof out->err, "%s: %s", pc->name, why ? why : (status ? status : "no answer"));
            yyjson_doc_free(d);
            continue;
        }
        yyjson_val *vd = yyjson_obj_get(root, "videoDetails");
        text_of(yyjson_obj_get(vd, "title"), out->title, sizeof out->title);
        clean_title(out->title);
        text_of(yyjson_obj_get(vd, "author"), out->artist, sizeof out->artist);
        const char *ls = yyjson_get_str(yyjson_obj_get(vd, "lengthSeconds"));
        out->secs = ls ? atoi(ls) : 0;

        // the best Opus audio that comes with a plain URL (251 is ~130 kbit/s)
        yyjson_val *fmts = yyjson_obj_get(yyjson_obj_get(root, "streamingData"), "adaptiveFormats");
        size_t i, max;
        yyjson_val *f, *best = NULL;
        long best_rate = -1;
        yyjson_arr_foreach(fmts, i, max, f) {
            const char *mime = yyjson_get_str(yyjson_obj_get(f, "mimeType"));
            if (!mime || strncmp(mime, "audio/webm", 10) || !strstr(mime, "opus")) continue;
            if (!yyjson_get_str(yyjson_obj_get(f, "url"))) continue;
            long rate = (long)yyjson_get_int(yyjson_obj_get(f, "bitrate"));
            if (rate > best_rate) { best_rate = rate; best = f; }
        }
        if (!best) {
            snprintf(out->err, sizeof out->err, "%s: no Opus audio with a plain URL", pc->name);
            yyjson_doc_free(d);
            continue;
        }
        out->url = strdup(yyjson_get_str(yyjson_obj_get(best, "url")));
        const char *cl = yyjson_get_str(yyjson_obj_get(best, "contentLength"));
        out->clen = cl ? atoll(cl) : -1;
        yyjson_doc_free(d);
        out->err[0] = 0;
        return 0;
    }
    return -1;
}

void yt_stream_free(yt_stream *s) {
    free(s->url);
    s->url = NULL;
}

// ------------------------------------------------------------------ links
static int query_param(const char *s, const char *key, char *out, size_t len) {
    size_t kl = strlen(key);
    for (const char *p = s; (p = strstr(p, key)); p++) {
        if (p != s && p[-1] != '?' && p[-1] != '&') continue;
        if (p[kl] != '=') continue;
        p += kl + 1;
        size_t n = strcspn(p, "&#? \t\r\n");
        if (n == 0 || n >= len) return 0;
        memcpy(out, p, n);
        out[n] = 0;
        return 1;
    }
    return 0;
}

static int id_ok(const char *s) {
    for (; *s; s++) if (!isalnum((unsigned char)*s) && *s != '-' && *s != '_') return 0;
    return 1;
}

int yt_parse_link(const char *s, char *video, size_t vlen, char *list, size_t llen) {
    video[0] = list[0] = 0;
    if (!strstr(s, "youtube.com") && !strstr(s, "youtu.be")) return 0;
    query_param(s, "v", video, vlen);
    query_param(s, "list", list, llen);
    const char *b = strstr(s, "youtu.be/");
    if (!video[0] && b) {
        b += 9;
        size_t n = strcspn(b, "?&#/ \t\r\n");
        if (n && n < vlen) { memcpy(video, b, n); video[n] = 0; }
    }
    if (!video[0] && (b = strstr(s, "/shorts/"))) {
        b += 8;
        size_t n = strcspn(b, "?&#/ \t\r\n");
        if (n && n < vlen) { memcpy(video, b, n); video[n] = 0; }
    }
    if (video[0] && (strlen(video) != 11 || !id_ok(video))) video[0] = 0;
    if (list[0] && !id_ok(list)) list[0] = 0;
    return video[0] || list[0];
}
