// Song covers: YouTube's thumbnail (480x360 JPEG, letterboxed) -> a centred square -> 256x256 PNG.
#include "cover.h"
#include "log.h"
#include "net.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define SIDE 256

// ---- a small PNG writer (RGB, uncompressed deflate blocks: a 256x256 cover is ~197 KB)
static uint32_t crc_table[256];
static void crc_init(void) {
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}
static uint32_t crc(const unsigned char *b, size_t n, uint32_t c) {
    c = ~c;
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ b[i]) & 0xff] ^ (c >> 8);
    return ~c;
}
static void be32(unsigned char *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static unsigned char *png_encode(const unsigned char *rgb, int w, int h, size_t *out_len) {
    if (!crc_table[1]) crc_init();
    size_t raw_len = (size_t)h * (1 + (size_t)w * 3);
    size_t blocks = (raw_len + 65534) / 65535;
    size_t zlen = 2 + raw_len + blocks * 5 + 4;
    size_t total = 8 + 25 + 12 + zlen + 12;
    unsigned char *png = malloc(total), *p = png;
    memcpy(p, "\x89PNG\r\n\x1a\n", 8); p += 8;
    // IHDR
    be32(p, 13); memcpy(p + 4, "IHDR", 4); be32(p + 8, (uint32_t)w); be32(p + 12, (uint32_t)h);
    p[16] = 8; p[17] = 2; p[18] = p[19] = p[20] = 0;
    be32(p + 21, crc(p + 4, 17, 0)); p += 25;
    // IDAT: zlib header, stored blocks, adler32
    be32(p, (uint32_t)zlen); memcpy(p + 4, "IDAT", 4);
    unsigned char *z = p + 8, *zp = z;
    *zp++ = 0x78; *zp++ = 0x01;
    uint32_t a = 1, b = 0;
    size_t left = raw_len, row = 0, col = 0;     // walk the filtered rows (filter byte 0 + pixels)
    while (left) {
        size_t n = left > 65535 ? 65535 : left;
        *zp++ = left == n;
        zp[0] = n & 0xff; zp[1] = n >> 8; zp[2] = ~n & 0xff; zp[3] = (~n >> 8) & 0xff; zp += 4;
        for (size_t i = 0; i < n; i++) {
            unsigned char v = col == 0 ? 0 : rgb[row * (size_t)w * 3 + col - 1];
            if (++col == 1 + (size_t)w * 3) { col = 0; row++; }
            *zp++ = v;
            a = (a + v) % 65521; b = (b + a) % 65521;
        }
        left -= n;
    }
    be32(zp, b << 16 | a); zp += 4;
    be32(zp, crc(p + 4, 4 + zlen, 0));
    p = zp + 4;
    be32(p, 0); memcpy(p + 4, "IEND", 4); be32(p + 8, crc(p + 4, 4, 0)); p += 12;
    *out_len = (size_t)(p - png);
    return png;
}

// Download the thumbnail and box-filter it to a centred square of `side` pixels, RGB. NULL on failure.
static unsigned char *cover_rgb(const char *video_id, int side) {
    char url[128];
    snprintf(url, sizeof url, "https://i.ytimg.com/vi/%s/hqdefault.jpg", video_id);
    http_resp r;
    int st = http_request("GET", url, "User-Agent: ytradio\r\n", NULL, 0, &r, 10);
    if (st != 200) { LOG("cover %s: %s", video_id, st ? "HTTP error" : r.err); http_free(&r); return NULL; }
    int w, h, ch;
    unsigned char *img = stbi_load_from_memory((const unsigned char *)r.body, (int)r.len, &w, &h, &ch, 3);
    http_free(&r);
    if (!img) { LOG("cover %s: can't decode", video_id); return NULL; }

    // hqdefault is 4:3 with black bars around 16:9 videos: find the picture, then take its centred square
    int top = 0, bottom = h - 1;
    #define DARK_ROW(y) ({ int d = 1; for (int x = 0; x < w && d; x += 8) { const unsigned char *px = img + ((size_t)(y) * w + x) * 3; d = px[0] < 24 && px[1] < 24 && px[2] < 24; } d; })
    while (top < h / 3 && DARK_ROW(top)) top++;
    while (bottom > h * 2 / 3 && DARK_ROW(bottom)) bottom--;
    int ph = bottom - top + 1, sq = ph < w ? ph : w;
    int x0 = (w - sq) / 2, y0 = top + (ph - sq) / 2;

    unsigned char *out = malloc((size_t)side * side * 3);
    if (!out) { stbi_image_free(img); return NULL; }
    for (int y = 0; y < side; y++)            // box filter down to side x side
        for (int x = 0; x < side; x++) {
            int sx0 = x0 + x * sq / side, sx1 = x0 + (x + 1) * sq / side;
            int sy0 = y0 + y * sq / side, sy1 = y0 + (y + 1) * sq / side;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sy1 <= sy0) sy1 = sy0 + 1;
            unsigned sum[3] = {0}, n = 0;
            for (int sy = sy0; sy < sy1; sy++)
                for (int sx = sx0; sx < sx1; sx++) {
                    const unsigned char *px = img + ((size_t)sy * w + sx) * 3;
                    sum[0] += px[0]; sum[1] += px[1]; sum[2] += px[2]; n++;
                }
            unsigned char *o = out + ((size_t)y * side + x) * 3;
            o[0] = (unsigned char)(sum[0] / n); o[1] = (unsigned char)(sum[1] / n); o[2] = (unsigned char)(sum[2] / n);
        }
    stbi_image_free(img);
    return out;
}

unsigned char *cover_png(const char *video_id, size_t *len) {
    unsigned char *out = cover_rgb(video_id, SIDE);
    if (!out) return NULL;
    unsigned char *png = png_encode(out, SIDE, SIDE, len);
    free(out);
    return png;
}

unsigned char *cover_rgba128(const char *video_id) {
    unsigned char *rgb = cover_rgb(video_id, 128);
    if (!rgb) return NULL;
    unsigned char *rgba = malloc(128 * 128 * 4);
    if (!rgba) { free(rgb); return NULL; }
    for (size_t i = 0, n = 128 * 128; i < n; i++) {
        rgba[i * 4 + 0] = rgb[i * 3 + 0];
        rgba[i * 4 + 1] = rgb[i * 3 + 1];
        rgba[i * 4 + 2] = rgb[i * 3 + 2];
        rgba[i * 4 + 3] = 0xFF;               // opaque: the icon is drawn flat
    }
    free(rgb);
    return rgba;
}
