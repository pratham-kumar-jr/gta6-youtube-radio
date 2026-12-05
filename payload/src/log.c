#include "log.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

static FILE *g_file;
static int g_udp = -1;

// Every line also goes out as a UDP broadcast on port 18194, so a computer on the same network can watch the
// payload start (nc -ul 18194), even if it can't write its log file.
void log_udp(const char *line) {
    if (g_udp < 0) {
        g_udp = socket(AF_INET, SOCK_DGRAM, 0);
        int one = 1;
        if (g_udp >= 0) setsockopt(g_udp, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    }
    if (g_udp < 0) return;
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(18194);
    sa.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    char b[1100];
    int n = snprintf(b, sizeof b, "ytradio: %s\n", line);
    sendto(g_udp, b, (size_t)n, 0, (struct sockaddr *)&sa, sizeof sa);
}
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

void log_open(const char *path) {
    pthread_mutex_lock(&g_mu);
    if (g_file) fclose(g_file);
    g_file = fopen(path, "w");          // a new log each start
    pthread_mutex_unlock(&g_mu);
}

void log_line(const char *fmt, ...) {
    char msg[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(msg, sizeof msg, fmt, a);
    va_end(a);
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char ts[16];
    strftime(ts, sizeof ts, "%H:%M:%S", &tm);
    pthread_mutex_lock(&g_mu);
    printf("%s %s\n", ts, msg);
    fflush(stdout);
    if (g_file) { fprintf(g_file, "%s %s\n", ts, msg); fflush(g_file); }
    log_udp(msg);
    pthread_mutex_unlock(&g_mu);
}

// ---- steps that may crash the payload on some consoles (system modules): a marker file is left while one runs,
// so if the payload dies there, the next start skips that step instead of dying again.
static char g_guard_dir[512] = ".";
void guard_dir(const char *dir) { snprintf(g_guard_dir, sizeof g_guard_dir, "%s", dir); }

int guard_begin(const char *name) {
    char path[600];
    snprintf(path, sizeof path, "%s/crashed-in-%s", g_guard_dir, name);
    FILE *f = fopen(path, "r");
    if (f) { fclose(f); log_line("%s: skipped (it stopped YT Radio last time; delete %s to try again)", name, path); return 0; }
    f = fopen(path, "w");
    if (f) fclose(f);
    log_line("%s ...", name);
    return 1;
}

void guard_end(const char *name) {
    char path[600];
    snprintf(path, sizeof path, "%s/crashed-in-%s", g_guard_dir, name);
    remove(path);
}
