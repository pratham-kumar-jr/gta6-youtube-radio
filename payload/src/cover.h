#pragma once
#include <stddef.h>

// The song's cover: its YouTube thumbnail cropped to a square, as a 256x256 PNG (malloc'd), or NULL.
unsigned char *cover_png(const char *video_id, size_t *len);

// The same cover as 128x128 RGBA (rows of 512 B), for the radio wheel's 128x128 icon texture.
// malloc'd, or NULL. RGBA because that is the image format the game's UI factory wants.
unsigned char *cover_rgba128(const char *video_id);
