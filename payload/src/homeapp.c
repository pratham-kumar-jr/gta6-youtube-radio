// The home-screen tile and the page it opens.
//
// The tile is a "web app": /user/app/YTRD00001/sce_sys/param.json with applicationCategoryType 65536 and a deeplinkUri,
// registered with sceAppInstUtilAppInstallTitleDir (as in the PS5 Payload SDK's install_app sample) by a small helper
// (src/tile/tile_main.c) that YT Radio starts through the console's ELF loader. Opening it starts
// the console's browser on http://127.0.0.1:<port>/app: a QR code of the phone remote's address, and a link to use the
// remote on the console itself.
#include "homeapp.h"
#include "lang.h"
#include "log.h"
#include "net.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "icon0_png.h"   // icon0_png[], icon0_png_len (generated from assets/icon0.png)
#include "qrcodegen.h"

#define APP_ID "YTRD00001"

const unsigned char *homeapp_icon(size_t *len) {
    *len = icon0_png_len;
    return icon0_png;
}

#ifdef YTR_PS5
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "tile_elf.h"   // tile_elf[], tile_elf_len: the helper (src/tile/tile_main.c)

static int write_if_changed(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "rb");
    if (f) {
        char *old = malloc(len + 1);
        size_t n = fread(old, 1, len + 1, f);
        fclose(f);
        int same = n == len && !memcmp(old, data, len);
        free(old);
        if (same) return 0;
    }
    f = fopen(path, "wb");
    if (!f) { LOG("home app: can't write %s", path); return -1; }
    fwrite(data, 1, len, f);
    fclose(f);
    return 1;
}

static const char *g_dir = ".";
void homeapp_set_dir(const char *dir) { g_dir = dir; }

void homeapp_install(int port) {
    const char *dir = "/user/app/" APP_ID, *sys = "/user/app/" APP_ID "/sce_sys";
    mkdir(dir, 0755);
    mkdir(sys, 0755);
    char param[768];
    int n = snprintf(param, sizeof param,
                     "{\"applicationCategoryType\":65536,\"titleId\":\"" APP_ID "\","
                     "\"deeplinkUri\":\"http://127.0.0.1:%d/app\","
                     "\"localizedParameters\":{\"defaultLanguage\":\"en-US\","
                     "\"en-US\":{\"titleName\":\"YT Radio\"},\"es-ES\":{\"titleName\":\"YT Radio\"},"
                     "\"es-419\":{\"titleName\":\"YT Radio\"}}}", port);
    int changed = 0, r;
    if ((r = write_if_changed("/user/app/" APP_ID "/sce_sys/param.json", param, (size_t)n)) < 0) return;
    changed |= r;
    if ((r = write_if_changed("/user/app/" APP_ID "/sce_sys/icon0.png", icon0_png, icon0_png_len)) < 0) return;
    changed |= r;
    if ((r = write_if_changed("/user/app/" APP_ID "/icon0.png", icon0_png, icon0_png_len)) < 0) return;
    changed |= r;
    char done[600];
    snprintf(done, sizeof done, "%s/home-app-registered", g_dir);
    FILE *df = fopen(done, "r");
    if (df) fclose(df);
    if (!changed && df) { LOG("home app: %s already installed", APP_ID); return; }
    if (changed) remove(done);
    remove("/data/gta6-yt-radio/crashed-in-home-app");     // (from the in-process attempt of older builds)

    // registering is done by a separate helper, so a failure there can't stop YT Radio
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(9021);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int ok = 0;
    if (s >= 0 && !connect(s, (struct sockaddr *)&a, sizeof a)) {
        size_t off = 0;
        while (off < tile_elf_len) { ssize_t k = write(s, tile_elf + off, tile_elf_len - off); if (k <= 0) break; off += (size_t)k; }
        ok = off == tile_elf_len;
    }
    if (s >= 0) close(s);
    if (ok) LOG("home app: helper started (result in %s/tile.log)", g_dir);
    else LOG("home app: the ELF loader didn't take the helper");
}
#else
static const char *g_dir = ".";
void homeapp_set_dir(const char *dir) { g_dir = dir; }

void homeapp_install(int port) { (void)port; }
#endif

// The QR code of text as an SVG path, malloc'd.
static char *qr_svg(const char *text) {
    uint8_t qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
    if (!qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                              qrcodegen_Mask_AUTO, true))
        return strdup("");
    int size = qrcodegen_getSize(qr), border = 4, n = size + border * 2;
    size_t cap = 512 + (size_t)size * (size_t)size * 16, len = 0;
    char *out = malloc(cap);
    len += (size_t)snprintf(out, cap,
                            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" shape-rendering=\"crispEdges\">"
                            "<rect width=\"100%%\" height=\"100%%\" fill=\"#fff\"/><path fill=\"#000\" d=\"", n, n);
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++)
            if (qrcodegen_getModule(qr, x, y))
                len += (size_t)snprintf(out + len, cap - len, "M%d,%dh1v1h-1z", x + border, y + border);
    snprintf(out + len, cap - len, "\"/></svg>");
    return out;
}

char *homeapp_page(int port) {
    char ip[16], url[64];
    net_lan_ip(ip, sizeof ip);
    snprintf(url, sizeof url, "http://%s:%d/", ip, port);
    char *svg = qr_svg(url);
    int es = lang_es();
    size_t cap = strlen(svg) + 4096;
    char *h = malloc(cap);
    snprintf(h, cap,
             "<!DOCTYPE html><html lang=\"%s\"><head><meta charset=\"utf-8\">"
             "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>YT Radio</title><style>"
             "body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;gap:6vw;"
             "background:#111;color:#eee;font:22px/1.4 system-ui,sans-serif}"
             ".qr{width:min(40vw,60vh);background:#fff;padding:12px;border-radius:16px}"
             "h1{font-size:44px;margin:0 0 8px;display:flex;align-items:center;gap:16px}h1 img{width:64px;height:64px}"
             "p{color:#aaa;margin:8px 0}b{color:#eee}a{display:inline-block;margin-top:24px;padding:14px 28px;"
             "border-radius:32px;background:#e62129;color:#fff;text-decoration:none;font-weight:600}"
             "a:focus{outline:4px solid #fff}"
             "</style></head><body><div class=\"qr\">%s</div><div><h1><img src=\"/icon.png\" alt=\"\">YT Radio</h1>"
             "<p>%s</p><p><b>%s</b></p><p>%s</p><a href=\"/\" autofocus>%s</a></div></body></html>",
             es ? "es" : "en", svg,
             es ? "Escanea el código con el móvil (misma red Wi-Fi) o abre:" : "Scan the code with your phone (same Wi-Fi), or open:",
             url,
             es ? "Busca canciones, pega listas y controla la radio del coche." : "Search for songs, paste playlists and control the car radio.",
             es ? "Usarlo aquí, en la consola" : "Use it here, on the console");
    free(svg);
    return h;
}
