// One song: download (ranged HTTPS) -> WebM demux -> Opus decode -> 48 kHz stereo s16 PCM.
#pragma once
#include <stdint.h>

#define TRACK_RATE 48000

// Receives decoded PCM (interleaved stereo). Return 0 to go on, -1 to stop (e.g. skipped).
typedef int (*pcm_sink)(const int16_t *pcm, int frames, void *ud);

// Plays the WebM/Opus audio at url (clen bytes, or -1) into sink. Returns 0 at the end of the song,
// 1 if the sink stopped it, -1 on an error, -2 if the server refused the audio (403) before any of it played.
int track_play(const char *url, long long clen, pcm_sink sink, void *ud);
