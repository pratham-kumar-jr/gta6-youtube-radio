#pragma once
#include <stddef.h>

// PS5: installs (once) the "YT Radio" tile on the home screen, which opens http://127.0.0.1:<port>/app.
void homeapp_set_dir(const char *data_dir);   // where "registered" is remembered
void homeapp_install(int port);
// The /app page: a QR code of the phone remote's address (malloc'd HTML).
char *homeapp_page(int port);
// The tile's icon (PNG), also served as /icon.png.
const unsigned char *homeapp_icon(size_t *len);
