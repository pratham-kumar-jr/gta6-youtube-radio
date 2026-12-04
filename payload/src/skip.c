#include "skip.h"
#include "log.h"
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "yyjson.h"

// sponsor, self-promotion, "subscribe" reminders, intros, outros, and the non-music parts of music videos
#define CATEGORIES "%5B%22sponsor%22%2C%22selfpromo%22%2C%22interaction%22%2C%22intro%22%2C%22outro%22%2C%22music_offtopic%22%5D"

static int cmp(const void *a, const void *b) {
    double d = ((const skip_seg *)a)->from - ((const skip_seg *)b)->from;
    return d < 0 ? -1 : d > 0;
}

int skip_segments(const char *video_id, skip_seg *segs, int max) {
    char url[512];
    snprintf(url, sizeof url, "https://sponsor.ajay.app/api/skipSegments?videoID=%s&categories=%s", video_id, CATEGORIES);
    http_resp r;
    int st = http_request("GET", url, "User-Agent: ytradio\r\n", NULL, 0, &r, 8);
    if (st != 200) {                     // 404: nothing marked for this video
        if (st != 404) LOG("skip: SponsorBlock didn't answer (%s)", st ? "HTTP error" : r.err);
        http_free(&r);
        return 0;
    }
    yyjson_doc *d = yyjson_read(r.body, r.len, 0);
    http_free(&r);
    if (!d) return 0;
    int n = 0;
    size_t i, imax;
    yyjson_val *e;
    yyjson_arr_foreach(yyjson_doc_get_root(d), i, imax, e) {
        const char *action = yyjson_get_str(yyjson_obj_get(e, "actionType"));
        yyjson_val *seg = yyjson_obj_get(e, "segment");
        if (n >= max || (action && strcmp(action, "skip")) || yyjson_arr_size(seg) != 2) continue;
        double a = yyjson_get_num(yyjson_arr_get(seg, 0)), b = yyjson_get_num(yyjson_arr_get(seg, 1));
        if (b - a < 0.5) continue;
        segs[n++] = (skip_seg){a, b};
    }
    yyjson_doc_free(d);
    qsort(segs, (size_t)n, sizeof *segs, cmp);
    int m = 0;                           // merge overlapping ones
    for (int k = 0; k < n; k++) {
        if (m && segs[k].from <= segs[m - 1].to + 0.2) { if (segs[k].to > segs[m - 1].to) segs[m - 1].to = segs[k].to; }
        else segs[m++] = segs[k];
    }
    return m;
}
