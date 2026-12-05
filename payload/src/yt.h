// YouTube InnerTube client: songs for a queue, search, and the audio URL of a song.
#pragma once
#include <stddef.h>

typedef struct {
    char id[16];          // video id (11 chars)
    char title[160];
    char artist[96];
    int secs;             // 0 if unknown
} yt_item;

typedef struct {
    char *url;            // malloc'd: the Opus (WebM) audio URL
    long long clen;       // its size in bytes (-1 if unknown)
    int secs;
    char title[160];
    char artist[96];
    char err[160];
} yt_stream;

// Songs of a playlist or mix, as the watch page's queue lists them (up to ~200 around video_id).
// Either argument may be NULL/"" (not both). A mix of one song: playlist "RD" + video id.
// Returns the number of items (0..max) or -1 on error; *title gets the playlist's name if there is one.
int yt_queue(const char *video_id, const char *playlist_id, yt_item *out, int max, char *title, size_t tlen);
// Videos matching q (no live streams, nothing longer than 20 minutes).
int yt_search(const char *q, yt_item *out, int max);
// The audio of one song. 0 on success (free with yt_stream_free).
int yt_player(const char *video_id, yt_stream *out);
void yt_stream_free(yt_stream *s);
// Forget the visitor id (YouTube refused it): the next request gets a new one.
void yt_new_visitor(void);

// A YouTube / YouTube Music link: its v= (or youtu.be/) id and list= id. Returns 1 if either was found.
int yt_parse_link(const char *s, char *video, size_t vlen, char *list, size_t llen);
