// HTTP/1.0 server: the stream for GTA6-FM, the phone remote and its small JSON API.
#include "server.h"
#include "homeapp.h"
#include "log.h"
#include "radio.h"
#include "yt.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "remote_html.h"   // remote_html[], remote_html_len (generated from remote.html)

typedef struct { int fd; char ip[16]; } client;
static int g_port;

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

static void reply(int fd, int status, const char *type, const char *body, size_t len) {
    const char *msg = status == 200 ? "OK" : status == 400 ? "Bad Request" : status == 403 ? "Forbidden" : "Not Found";
    char head[256];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nCache-Control: no-cache\r\nContent-Length: %zu\r\n\r\n",
                     status, msg, type, len);
    if (!send_all(fd, head, (size_t)n) && len) send_all(fd, body, len);
}

static void reply_json(int fd, const char *json) { reply(fd, 200, "application/json", json, strlen(json)); }

static void reply_msg(int fd, int ok, const char *msg) {
    char out[512];
    size_t n = (size_t)snprintf(out, sizeof out, "{\"ok\":%s,\"msg\":\"", ok ? "true" : "false");
    for (const char *p = msg; *p && n < sizeof out - 8; p++) {
        if (*p == '"' || *p == '\\') out[n++] = '\\';
        out[n++] = (unsigned char)*p < 0x20 ? ' ' : *p;
    }
    snprintf(out + n, sizeof out - n, "\"}");
    reply_json(fd, out);
}

// Query parameter `key` of the query string, percent-decoded. 1 if found.
static int param(const char *query, const char *key, char *out, size_t len) {
    size_t kl = strlen(key);
    for (const char *p = query; p && *p;) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            p += kl + 1;
            size_t n = 0;
            while (*p && *p != '&' && n < len - 1) {
                if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
                    char h[3] = {p[1], p[2], 0};
                    out[n++] = (char)strtol(h, NULL, 16);
                    p += 3;
                } else { out[n++] = *p == '+' ? ' ' : *p; p++; }
            }
            out[n] = 0;
            return 1;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    out[0] = 0;
    return 0;
}

static const char *header(const char *head, const char *name, char *out, size_t len) {
    size_t nl = strlen(name);
    for (const char *p = strstr(head, "\r\n"); p; p = strstr(p, "\r\n")) {
        p += 2;
        if (!strncasecmp(p, name, nl) && p[nl] == ':') {
            p += nl + 1;
            while (*p == ' ') p++;
            size_t n = strcspn(p, "\r\n");
            if (n >= len) n = len - 1;
            memcpy(out, p, n);
            out[n] = 0;
            return out;
        }
    }
    out[0] = 0;
    return NULL;
}

static void api_search(int fd, const char *query) {
    char qs[400];
    param(query, "q", qs, sizeof qs);
    yt_item *items = calloc(20, sizeof *items);
    int n = qs[0] ? yt_search(qs, items, 20) : 0;
    size_t cap = 512 + 20 * 700, len = 0;
    char *out = malloc(cap);
    len += (size_t)snprintf(out, cap, "{\"results\":[");
    for (int i = 0; i < n; i++) {
        len += (size_t)snprintf(out + len, cap - len, "%s{\"id\":\"%s\",\"secs\":%d,\"title\":\"", i ? "," : "", items[i].id, items[i].secs);
        for (int f = 0; f < 2; f++) {
            for (const char *p = f ? items[i].artist : items[i].title; *p && len < cap - 16; p++) {
                if (*p == '"' || *p == '\\') out[len++] = '\\';
                out[len++] = (unsigned char)*p < 0x20 ? ' ' : *p;
            }
            len += (size_t)snprintf(out + len, cap - len, f ? "\"}" : "\",\"artist\":\"");
        }
    }
    snprintf(out + len, cap - len, "],\"ok\":%s}", n >= 0 ? "true" : "false");
    reply_json(fd, out);
    free(out);
    free(items);
}

static void api_cmd(int fd, const char *query) {
    char c[32], v[16];
    param(query, "c", c, sizeof c);
    int has_v = param(query, "v", v, sizeof v) || param(query, "i", v, sizeof v);
    int n = has_v ? atoi(v) : 0;
    if (!strcmp(c, "toggle")) radio_toggle();
    else if (!strcmp(c, "next")) radio_next();
    else if (!strcmp(c, "prev")) radio_prev();
    else if (!strcmp(c, "jump") && has_v) radio_jump(n);
    else if (!strcmp(c, "vol") && has_v) radio_set_volume(n);
    else if (!strcmp(c, "popups") && has_v) radio_set_popups(n);
    else if (!strcmp(c, "gta") && has_v) { char m[200]; int rc = radio_set_gta(n, m, sizeof m); reply_msg(fd, rc == 0, m); return; }
    else if (!strcmp(c, "station_next")) radio_ps5_cmd("next", NULL, 0);
    else if (!strcmp(c, "station_prev")) radio_ps5_cmd("prev", NULL, 0);
    else if (!strcmp(c, "radiovol") && has_v) {
        char cmd[16];
        snprintf(cmd, sizeof cmd, "vol %d", n < 0 ? 0 : n > 100 ? 100 : n);
        radio_ps5_cmd(cmd, NULL, 0);
    } else { reply_msg(fd, 0, "unknown command"); return; }
    reply_msg(fd, 1, "");
}

static void *client_thread(void *arg) {
    client *cl = arg;
    int fd = cl->fd;
    struct timeval tv = {10, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char req[8192];
    size_t n = 0;
    while (n < sizeof req - 1) {
        ssize_t r = recv(fd, req + n, sizeof req - 1 - n, 0);
        if (r <= 0) break;
        n += (size_t)r;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[n] = 0;
    char method[8] = "", target[2048] = "";
    if (sscanf(req, "%7s %2047s", method, target) != 2) goto out;
    char *query = strchr(target, '?');
    if (query) *query++ = 0;
    const char *path = target;
    char ua[256], icy[8], xytr[8];
    header(req, "User-Agent", ua, sizeof ua);
    int is_icy = header(req, "Icy-MetaData", icy, sizeof icy) && !strcmp(icy, "1");
    int is_post = !strcmp(method, "POST");
    int is_browser = strcasestr(ua, "mozilla") != NULL;

    if (is_post && !header(req, "X-YTR", xytr, sizeof xytr)) {   // a page on another site can't send this header
        reply(fd, 403, "text/plain", "forbidden\n", 10);
        goto out;
    }
    if (!strcmp(path, "/status")) {
        char *j = radio_status_json();
        reply_json(fd, j);
        free(j);
    } else if ((!strcmp(path, "/") || !strcmp(path, "/remote")) && is_browser && !is_icy) {
        reply(fd, 200, "text/html; charset=utf-8", (const char *)remote_html, remote_html_len);
    } else if (!strcmp(path, "/app")) {
        char *h = homeapp_page(g_port);
        reply(fd, 200, "text/html; charset=utf-8", h, strlen(h));
        free(h);
    } else if (!strcmp(path, "/icon.png")) {
        LOG("icon asked by %s (%s)", cl->ip, ua[0] ? ua : "no user agent");
        size_t n;
        const unsigned char *png = homeapp_icon(&n);
        reply(fd, 200, "image/png", (const char *)png, n);
    } else if (!strcmp(path, "/cover.png")) {
        LOG("cover asked by %s (%s)", cl->ip, ua[0] ? ua : "no user agent");
        size_t n = 0;
        unsigned char *png = radio_cover(&n);
        if (png) reply(fd, 200, "image/png", (const char *)png, n);
        else reply(fd, 404, "text/plain", "no cover yet\n", 13);
        free(png);
    } else if (!strcmp(path, "/api/now")) {
        char *j = radio_now_json();
        reply_json(fd, j);
        free(j);
    } else if (!strcmp(path, "/api/search")) {
        api_search(fd, query);
    } else if (!strcmp(path, "/api/cmd") && is_post) {
        api_cmd(fd, query);
    } else if (!strcmp(path, "/api/load") && is_post) {
        char link[1024], msg[256];
        param(query, "link", link, sizeof link);
        int rc = radio_load_link(link, msg, sizeof msg);
        reply_msg(fd, rc == 0, msg);
    } else if (!strcmp(path, "/api/play") && is_post) {
        char id[32], msg[256];
        param(query, "id", id, sizeof id);
        int ok = strlen(id) == 11;
        for (const char *p = id; ok && *p; p++) ok = isalnum((unsigned char)*p) || *p == '-' || *p == '_';
        if (!ok) reply_msg(fd, 0, "bad song id");
        else { int rc = radio_play_song(id, msg, sizeof msg); reply_msg(fd, rc == 0, msg); }
    } else if (!strcmp(path, "/") || !strcmp(path, "/ytm") || !strcmp(path, "/next") || !strcmp(path, "/prev") ||
               !strcmp(path, "/listen")) {
        if (!strcmp(path, "/next")) radio_next();
        else if (!strcmp(path, "/prev")) radio_prev();
        struct timeval none = {0, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &none, sizeof none);
        radio_serve_listener(fd, cl->ip, is_icy, path);
    } else {
        reply(fd, 404, "text/plain", "not found\n", 10);
    }
out:
    close(fd);
    free(cl);
    return NULL;
}

int server_run(int port) {
    g_port = port;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&sa, sizeof sa) || listen(s, 16)) {
        LOG("can't listen on port %d: %s", port, strerror(errno));
        close(s);
        return -1;
    }
    for (;;) {
        struct sockaddr_in ca;
        socklen_t cl_len = sizeof ca;
        int fd = accept(s, (struct sockaddr *)&ca, &cl_len);
        if (fd < 0) { if (errno == EINTR) continue; usleep(100000); continue; }
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        client *c = malloc(sizeof *c);
        c->fd = fd;
        inet_ntop(AF_INET, &ca.sin_addr, c->ip, sizeof c->ip);
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 512 * 1024);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_t t;
        if (pthread_create(&t, &a, client_thread, c)) { close(fd); free(c); }
        pthread_attr_destroy(&a);
    }
}
