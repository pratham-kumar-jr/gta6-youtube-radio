// The radio: a queue of YouTube songs played in real time as one endless MP3 stream.
#pragma once
#include <stddef.h>

#define BITRATE 192                    // kbit/s
#define METAINT 16000                  // ICY: audio bytes between title blocks

typedef struct {
    const char *data_dir;              // state.txt is kept here
    int follow;                        // play only while GTA6-FM is playing our station
    int ctl_port;                      // GTA6-FM's UDP control port (9112)
    int port;                          // our HTTP port (pop-ups fetch the cover from it)
} radio_opts;

void radio_start(const radio_opts *o);

// Phone remote commands
void radio_toggle(void);
void radio_next(void);
void radio_prev(void);
void radio_jump(int index);            // play queue entry `index`
void radio_set_volume(int v);          // song volume 0..100
void radio_set_popups(int on);         // "now playing" pop-ups on the TV
int radio_set_gta(int on, char *msg, size_t mlen);   // GTA VI: start GTA6-FM (and keep starting it) or not
// The current song's cover (PNG, malloc'd) once it has been fetched, else NULL.
unsigned char *radio_cover(size_t *len);
// Load: a YouTube link (playlist or song), or a song id to play now followed by a mix of it.
int radio_load_link(const char *link, char *msg, size_t mlen);
int radio_play_song(const char *video_id, char *msg, size_t mlen);
// A GTA6-FM command over UDP ("next", "prev", "vol N", "status"); the reply (status) goes to reply.
int radio_ps5_cmd(const char *cmd, char *reply, size_t rlen);

// JSON for the remote (malloc'd)
char *radio_now_json(void);
char *radio_status_json(void);

// A stream listener: blocks, sending MP3 (with ICY titles if icy) until the client goes away.
void radio_serve_listener(int fd, const char *ip, int icy, const char *path);
