/* Compiles the public header as strict C17 and exercises the API without
 * any input file (always runs). */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "thd/thd.h"

#define EXPECT(c)                                                        \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "EXPECT failed: %s (line %d)\n", #c, __LINE__); \
            return 1;                                                    \
        }                                                                \
    } while (0)

int main(void) {
    EXPECT(thd_version() == ((THD_VERSION_MAJOR << 16) | (THD_VERSION_MINOR << 8) | THD_VERSION_PATCH));
    EXPECT(strlen(thd_version_string()) > 0);
    EXPECT(strcmp(thd_status_string(THD_OK), "ok") == 0);

    thd_decoder* d = NULL;
    EXPECT(thd_decoder_create(NULL, NULL) == THD_ERROR_INVALID_ARGUMENT);
    thd_decoder_options bad;
    memset(&bad, 0, sizeof bad);
    EXPECT(thd_decoder_create(&bad, &d) == THD_ERROR_STRUCT_SIZE && d == NULL);
    thd_decoder_options opt;
    thd_decoder_options_init(&opt);
    opt.presentation = 99;
    EXPECT(thd_decoder_create(&opt, &d) == THD_ERROR_INVALID_ARGUMENT);
    opt.presentation = THD_PRESENTATION_BEST8;
    EXPECT(thd_decoder_create(&opt, &d) == THD_OK && d != NULL);

    const unsigned char junk[7] = {1, 2, 3, 4, 5, 6, 7};
    EXPECT(thd_decoder_push(d, junk, sizeof junk) == THD_OK);
    EXPECT(thd_decoder_push(d, NULL, 3) == THD_ERROR_INVALID_ARGUMENT);
    thd_frame f;
    memset(&f, 0, sizeof f);
    EXPECT(thd_decoder_next(d, &f) == THD_ERROR_STRUCT_SIZE);
    thd_frame_init(&f);
    EXPECT(thd_decoder_next(d, &f) == THD_NEED_MORE_DATA);
    EXPECT(thd_decoder_finish(d) == THD_OK);
    EXPECT(thd_decoder_next(d, &f) == THD_END_OF_STREAM);
    EXPECT(thd_decoder_channel_label(d, 0) == NULL);

    thd_report r;
    thd_report_init(&r);
    EXPECT(thd_decoder_get_report(d, &r) == THD_OK);
    EXPECT(r.no_stream == 1 && r.access_units == 0 && r.leading_bytes_skipped == 7);
    /* A caller built against 0.5.0 (report without the tail fields) is still
     * accepted, and nothing beyond its struct_size is written. */
    {
        union {
            thd_report rep;
            unsigned char raw[sizeof(thd_report)];
        } buf;
        unsigned char* raw = buf.raw;
        memset(raw, 0xEE, sizeof buf.raw);
        thd_report* old = &buf.rep;
        old->struct_size = (uint32_t)offsetof(thd_report, tail_unverified_units);
        EXPECT(thd_decoder_get_report(d, old) == THD_OK);
        EXPECT(old->no_stream == 1);
        EXPECT(raw[offsetof(thd_report, tail_unverified_units)] == 0xEE);
        old->struct_size = 8;
        EXPECT(thd_decoder_get_report(d, old) == THD_ERROR_STRUCT_SIZE);
    }
    thd_decoder_destroy(d);
    thd_decoder_destroy(NULL);
    printf("C17 API checks passed\n");
    return 0;
}
