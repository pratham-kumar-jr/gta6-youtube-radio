// ytradio: YouTube Music as an MP3 radio stream for GTA6-FM, played by the PS5 itself (no computer).
//
// On the PS5 (ytradio.elf, sent to the ELF loader) it serves on port 8010:
//   /ytm /next /prev   the stream (GTA6-FM stations: http://127.0.0.1:8010/ytm ...)
//   /                  the phone remote (open http://<ps5-ip>:8010/ on a phone)
//   /status            JSON
// The same code builds for macOS/Linux (make host) to test it on a computer.
#include "homeapp.h"
#include "lang.h"
#include "log.h"
#include "net.h"
#include "notify.h"
#include "radio.h"
#include "server.h"
#include "svc.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define VERSION "0.1.0"
#define LOCK_PORT 18195                // UDP 127.0.0.1: one copy at a time; "quit" stops the running one (GTA6-FM uses 9110, 9112, 9119)

#define notify notify_text

static void *lock_thread(void *arg) {
    int s = (int)(intptr_t)arg;
    char b[16];
    for (;;) {
        ssize_t n = recv(s, b, sizeof b - 1, 0);
        if (n == 4 && !memcmp(b, "quit", 4)) {
            log_open("/dev/null");      // the new copy owns the log file now
            exit(0);
        }
    }
    return NULL;
}

// Becomes the only running copy: asks an older one to quit and takes its place. If the lock port can't be had
// (another program holds it), goes on without it: the stream port then decides.
static void single_instance(void) {
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(LOCK_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int err = 0;
    for (int attempt = 0; attempt < 15; attempt++) {
        int s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) { err = errno; break; }
        if (!bind(s, (struct sockaddr *)&sa, sizeof sa)) {
            pthread_t t;
            pthread_create(&t, NULL, lock_thread, (void *)(intptr_t)s);
            pthread_detach(t);
            return;
        }
        err = errno;
        if (attempt == 0) LOG("lock port %d: %s: asking a running copy to quit", LOCK_PORT, strerror(err));
        sendto(s, "quit", 4, 0, (struct sockaddr *)&sa, sizeof sa);
        close(s);
        if (err != EADDRINUSE) break;
        usleep(200000);
    }
    LOG("no lock port (%s): going on without it", strerror(err));
}

static void usage(void) {
    puts("usage: ytradio [--port 8010] [--data-dir DIR] [--ctl-port 9112] [--no-follow] [--stations]\n"
         "  --no-follow  keep playing when GTA VI isn't playing our station\n"
         "  --stations   print station lines for an external player and exit");
}

int main(int argc, char **argv) {
    log_udp("main");
    signal(SIGPIPE, SIG_IGN);
    int port = 8010, stations = 0;
    radio_opts o = {0};
    o.follow = 1;
    o.ctl_port = 9112;
#ifdef YTR_PS5
    o.data_dir = "/data/gta6-yt-radio";
#else
    o.data_dir = ".";
#endif
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--data-dir") && i + 1 < argc) o.data_dir = argv[++i];
        else if (!strcmp(argv[i], "--ctl-port") && i + 1 < argc) o.ctl_port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-follow")) o.follow = 0;
        else if (!strcmp(argv[i], "--stations")) stations = 1;
        else { usage(); return strcmp(argv[i], "--help") && strcmp(argv[i], "-h") ? 2 : 0; }
    }

    char ip[16];
    net_lan_ip(ip, sizeof ip);
#ifdef YTR_PS5
    const char *stream_host = "127.0.0.1";     // GTA6-FM runs on the same console
#else
    const char *stream_host = ip;
#endif
    if (stations) {
        printf("# YT Radio (ytradio). Stations are sorted by name; the first one is the default.\n"
               "# On \"!1 YT Music\", R1 + D-pad Right = next song, R1 + D-pad Left = previous song.\n"
               "!1 YT Music=http://%s:%d/ytm\n!2 YT Music next song=http://%s:%d/next\n"
               "~ YT Music previous song=http://%s:%d/prev\n",
               stream_host, port, stream_host, port, stream_host, port);
        return 0;
    }

    log_udp("mkdir");
    mkdir(o.data_dir, 0755);
    guard_dir(o.data_dir);
    lang_set_dir(o.data_dir);
    homeapp_set_dir(o.data_dir);
    char logpath[512];
    snprintf(logpath, sizeof logpath, "%s/ytradio.log", o.data_dir);
    log_udp(logpath);
    log_open(logpath);
    LOG("ytradio " VERSION " starting");
    single_instance();

    o.port = port;
    radio_start(&o);
    LOG("stream:       http://%s:%d/ytm   (next: /next, previous: /prev, status: /status)", stream_host, port);
    LOG("PHONE REMOTE: http://%s:%d/  (same Wi-Fi)", ip, port);
#ifdef YTR_PS5
    // The fused build plays through the console itself: start the speaker service
    // (injected into SceShellUI) before the radio can need it.
    LOG("speaker service: %d bytes embedded", svc_size());
    svc_start();
#endif
    char msg[160];
    snprintf(msg, sizeof msg, L("YT Radio está en marcha\nMando en el móvil: http://%s:%d/",
                                "YT Radio is on\nPhone remote: http://%s:%d/"), ip, port);
    LOG("notification ...");
    notify(msg);
    homeapp_install(port);
    LOG("ready");
    if (server_run(port)) {
        LOG("port %d is busy: is YT Radio already running?", port);
        snprintf(msg, sizeof msg, L("YT Radio: el puerto %d está ocupado", "YT Radio: port %d is busy"), port);
        notify(msg);
        return 1;
    }
    return 0;
}
