// ytradio-tile: a one-shot helper that registers the "YT Radio" tile on the home screen. YT Radio writes the tile's
// files (/user/app/YTRD00001) and starts this through the console's ELF loader; it is a separate program so that, if
// registering fails on some console, YT Radio itself keeps running. Linked like the PS5 Payload SDK's install_app
// sample. Result: /data/gta6-yt-radio/tile.log, and home-app-registered when it worked.
#include <stdio.h>

int sceAppInstUtilInitialize(void);
int sceAppInstUtilAppInstallTitleDir(const char *title_id, const char *dir, void *unused);

int main(void) {
    FILE *log = fopen("/data/gta6-yt-radio/tile.log", "w");
    int e = sceAppInstUtilInitialize();
    if (log) fprintf(log, "sceAppInstUtilInitialize: %x\n", (unsigned)e);
    if (!e) {
        e = sceAppInstUtilAppInstallTitleDir("YTRD00001", "/user/app/", 0);
        if (log) fprintf(log, "sceAppInstUtilAppInstallTitleDir: %x\n", (unsigned)e);
        if (!e) { FILE *ok = fopen("/data/gta6-yt-radio/home-app-registered", "w"); if (ok) fclose(ok); }
    }
    if (log) fclose(log);
    return e ? 1 : 0;
}
