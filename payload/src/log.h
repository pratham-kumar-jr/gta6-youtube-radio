#pragma once
#include <stdio.h>

// Log to stdout and to the log file (log_open); timestamps added.
void log_udp(const char *line);
void log_open(const char *path);
void log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) log_line(__VA_ARGS__)

// Crash guard for risky steps: if (guard_begin("x")) { ...; guard_end("x"); }
void guard_dir(const char *dir);
int guard_begin(const char *name);
void guard_end(const char *name);
