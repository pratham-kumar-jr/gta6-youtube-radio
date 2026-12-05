// Networking: DNS, TCP connect, and an HTTP/HTTPS client (TLS by BearSSL).
#pragma once
#include <stddef.h>

// Resolve host (IPv4) into a dotted string. 0 on success. Results are cached for a few minutes.
int net_resolve(const char *host, char *ip, size_t iplen);
// TCP connect; send/receive time out after timeout_s. Returns a socket or -1.
int net_connect(const char *host, int port, int timeout_s);
// This device's LAN address (no packet is sent), or "0.0.0.0".
void net_lan_ip(char *ip, size_t len);
// 32 random bytes for the TLS engine.
void net_random(unsigned char *out, size_t n);

typedef struct {
    int status;          // HTTP status, 0 if the request failed
    char *body;          // malloc'd and NUL-terminated (free with http_free)
    size_t len;
    long long total;     // from Content-Range ".../total", else -1
    char err[160];
} http_resp;

// method "GET" or "POST"; url http:// or https://; headers: extra "Name: value\r\n" lines (or NULL).
// Follows up to 4 redirects. Returns resp->status (0 on error, with resp->err set).
int http_request(const char *method, const char *url, const char *headers,
                 const char *body, size_t body_len, http_resp *resp, int timeout_s);
void http_free(http_resp *r);
