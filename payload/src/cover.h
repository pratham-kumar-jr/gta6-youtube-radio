#pragma once
#include <stddef.h>

// The song's cover: its YouTube thumbnail cropped to a square, as a 256x256 PNG (malloc'd), or NULL.
unsigned char *cover_png(const char *video_id, size_t *len);
