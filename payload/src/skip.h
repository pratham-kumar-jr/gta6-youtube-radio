// SponsorBlock (sponsor.ajay.app): the parts of a video that aren't the song (label promos, dialogue, intros,
// outros, sponsors), as marked by its community, so the radio can leave them out.
#pragma once

#define SKIP_MAX 16

typedef struct { double from, to; } skip_seg;

// Fills segs (sorted, merged) for video_id. Returns how many (0 if none, or the service didn't answer).
int skip_segments(const char *video_id, skip_seg *segs, int max);
