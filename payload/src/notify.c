// PS5 notifications: plain text (sceKernelSendNotificationRequest) and the rich "toast" with an image
// (sceNotificationSend, as in the PS5 Payload SDK's notify sample), loaded at run time.
#include "notify.h"
#include "log.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef YTR_PS5
int sceKernelSendNotificationRequest(int, void *, size_t, int);
int sceNotificationSend(int user, int logged, const char *payload);   // libSceNotification (GTA6-FM links it too)

void notify_text(const char *msg) {
    struct { char pad[45]; char message[3075]; } req;   // the system's notification request
    memset(&req, 0, sizeof req);
    snprintf(req.message, sizeof req.message, "%s", msg);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

static int (*g_send)(int user, int logged, const char *payload);
static int g_tried;

// JSON string body (no quotes) of s
static void jesc(char *out, size_t cap, const char *s) {
    size_t n = 0;
    for (; *s && n + 7 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[n++] = '\\'; out[n++] = (char)c; }
        else if (c < 0x20) n += (size_t)snprintf(out + n, cap - n, "\\u%04x", c);
        else out[n++] = (char)c;
    }
    out[n] = 0;
}

void notify_song(const char *png_path, const char *title, const char *artist) {
    if (!g_tried) {
        g_tried = 1;
        if (!guard_begin("rich-notifications")) goto plain;
        g_send = sceNotificationSend;
    }
plain:
    if (!g_send) {
        char msg[400];
        snprintf(msg, sizeof msg, "%s\n%s", title, artist);
        notify_text(msg);
        return;
    }
    char t[400], a[200], icon[400];
    jesc(t, sizeof t, title);
    jesc(a, sizeof a, artist[0] ? artist : "YT Radio");
    if (png_path) snprintf(icon, sizeof icon, "\"icon\":{\"type\":\"Url\",\"parameters\":{\"url\":\"%s\"}},", png_path);
    else icon[0] = 0;
    static unsigned seq;
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S.000Z", &tm);
    char json[2048];
    snprintf(json, sizeof json,
             "{\"rawData\":{\"viewTemplateType\":\"InteractiveToastTemplateB\",\"channelType\":\"Downloads\","
             "\"useCaseId\":\"IDC\",\"toastOverwriteType\":\"InQueue\",\"isImmediate\":true,\"priority\":100,"
             "\"viewData\":{%s\"message\":{\"body\":\"%s\"},\"subMessage\":{\"body\":\"%s\"}},"
             "\"platformViews\":{\"previewDisabled\":{\"viewData\":{\"message\":{\"body\":\"%s\"}}}}},"
             "\"createdDateTime\":\"%s\",\"localNotificationId\":\"%u\"}",
             icon, t, a, t, when, 61800000u + (seq++ % 100000u));
    int first = g_tried == 1;
    g_tried = 2;
    int e = g_send(0xFE, 0, json);           // 0xFE: the system's own user
    if (first) guard_end("rich-notifications");   // loading and the first send both came through
    LOG("notify: pop-up sent (%x)", (unsigned)e);
    if (e) { LOG("notify: sceNotificationSend %x", (unsigned)e); char msg[400]; snprintf(msg, sizeof msg, "%s\n%s", title, artist); notify_text(msg); }
}
#else
void notify_text(const char *msg) { (void)msg; }
void notify_song(const char *png_path, const char *title, const char *artist) {
    LOG("now playing pop-up: %s / %s (%s)", title, artist, png_path ? png_path : "no cover");
}
#endif
