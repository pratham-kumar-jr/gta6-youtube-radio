// The speaker link: PCM to the speaker service injected into SceShellUI.
#pragma once
#include <stdint.h>

#define SPEAKER_RATE 48000
#define SPEAKER_CH   2
#define PCM_FRAMES   1152               // frames per send (matches the old MP3 pass)

int speaker_open(void);
void speaker_close(void);
// Open the console's audio output (BEGIN). Called on the first PCM write too.
int speaker_begin(void);
// Send 48 kHz stereo int16. Returns 0, or -1 if the service is unreachable.
int speaker_write(const int16_t *pcm, int frames);
// Drop what the service has buffered: used when a song is skipped.
int speaker_flush(void);
int speaker_pause(int on);
int speaker_set_volume(int v);          // 0..100
int speaker_volume(void);
// 1 if the service answered a PING within wait_ms.
int speaker_alive(int wait_ms);
