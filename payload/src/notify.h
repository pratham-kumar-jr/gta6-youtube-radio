#pragma once

// A plain PS5 notification (text only). Does nothing on a computer.
void notify_text(const char *msg);
// A "now playing" pop-up: the cover image (a URL, e.g. our own /cover.png, or NULL), the title and the artist.
// Falls back to a text notification if the system's rich notifications can't be used.
void notify_song(const char *png_path, const char *title, const char *artist);
