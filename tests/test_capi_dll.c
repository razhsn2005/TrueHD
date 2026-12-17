/* Exercise the actual import library and DLL using a strict C17 client. */
#include <stdio.h>
#include <string.h>
#include "thd/thd.h"

#define EXPECT(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s failed\n", __LINE__, #expr); return 1; \
} } while (0)

/* Frozen field order from 066c6a5:include/thd/thd.h, including implicit padding. */
typedef struct {
    uint32_t struct_size;
    uint64_t access_units, bytes_in, leading_bytes_skipped, damaged_bytes_skipped;
    uint64_t resyncs, truncated_tail_bytes, check_word_failures, segments_failed;
    uint64_t restart_crc_failures, concealed_units, gap_fills, gap_samples, discontinuities;
    uint64_t lossless_compared, lossless_failed, lossless_unverifiable;
    uint32_t substreams, substreams_lossless_unverified, measured_peak_bits, measured_unused_lsbs;
    int32_t outcome, no_stream, presentation_missing;
} report_050;

typedef struct {
    report_050 report;
    unsigned char sentinel[16];
} guarded_report;

_Static_assert(sizeof(report_050) == 168, "MinGW x64 0.5.0 ABI");
_Static_assert(offsetof(guarded_report, sentinel) == sizeof(report_050), "guard must be adjacent");
_Static_assert(offsetof(thd_report, tail_unverified_units) == sizeof(report_050), "ABI prefix");

static int legacy_client(thd_decoder* d) {
    /* Provide full backing storage so a regression hits the sentinel, not the stack. */
    union { guarded_report old; thd_report current; } storage;
    memset(&storage, 0xA5, sizeof storage);
    (thd_report_init)(&storage.current); /* direct legacy symbol */
    unsigned changed = 0;
    for (size_t i = 0; i < sizeof storage.old.sentinel; ++i)
        changed += storage.old.sentinel[i] != 0xA5;
    printf("legacy=%zu current=%zu presentation_missing=%zu init=%u guard changes=%u\n",
           sizeof(report_050), sizeof(thd_report), offsetof(report_050, presentation_missing),
           storage.old.report.struct_size, changed);
    EXPECT(changed == 0 && storage.old.report.struct_size == sizeof(report_050));
    const unsigned char* bytes = (const unsigned char*)&storage;
    for (size_t i = sizeof(uint32_t); i < sizeof(report_050); ++i)
        EXPECT(bytes[i] == 0);
    EXPECT(thd_decoder_get_report(d, &storage.current) == THD_OK);
    EXPECT(storage.old.report.struct_size == sizeof(report_050));
    EXPECT(storage.old.report.no_stream == 1 && storage.old.report.access_units == 0);
    for (size_t i = 0; i < sizeof storage.old.sentinel; ++i)
        EXPECT(storage.old.sentinel[i] == 0xA5);
    return 0;
}

static int sizes(thd_decoder* d) {
    struct { thd_report r; unsigned char extra[16]; } future;
    thd_report* r = &future.r;
    unsigned char* bytes = (unsigned char*)&future;
    (thd_report_init)(NULL);
    thd_report_init_sized(NULL, sizeof *r);
    EXPECT(thd_decoder_get_report(d, NULL) == THD_ERROR_INVALID_ARGUMENT);
    EXPECT(thd_decoder_get_report(NULL, r) == THD_ERROR_INVALID_ARGUMENT);
    for (size_t n = 0; n <= sizeof r->struct_size; ++n) {
        memset(&future, 0xA5, sizeof future);
        thd_report_init_sized(r, n);
        if (n < sizeof r->struct_size) {
            for (size_t i = 0; i < n; ++i)
                EXPECT(bytes[i] == 0);
        } else {
            EXPECT(r->struct_size == n);
        }
        for (size_t i = n; i < sizeof future; ++i)
            EXPECT(bytes[i] == 0xA5);
        r->struct_size = (uint32_t)n;
        EXPECT(thd_decoder_get_report(d, r) == THD_ERROR_STRUCT_SIZE);
    }
    thd_report_init_sized(r, sizeof future);
    EXPECT(r->struct_size == sizeof future);
    for (size_t i = sizeof r->struct_size; i < sizeof future; ++i)
        EXPECT(bytes[i] == 0);
    memset(future.extra, 0xA5, sizeof future.extra);
    EXPECT(thd_decoder_get_report(d, r) == THD_OK);
    EXPECT(r->struct_size == sizeof future && r->no_stream);
    for (size_t i = 0; i < sizeof future.extra; ++i)
        EXPECT(future.extra[i] == 0xA5);
    return 0;
}

static int decode(thd_decoder* d, const char* path) {
    FILE* file = fopen(path, "rb");
    EXPECT(file != NULL);
    uint8_t input[8192];
    size_t n, total = 0;
    while ((n = fread(input, 1, sizeof input, file)) != 0) {
        EXPECT(thd_decoder_push(d, input, n) == THD_OK);
        total += n;
    }
    EXPECT(feof(file) && !ferror(file));
    EXPECT(fclose(file) == 0);
    EXPECT(thd_decoder_finish(d) == THD_OK);
    thd_frame f;
    thd_frame_init(&f);
    size_t frames = 0, samples = 0, values = 0;
    thd_status status;
    while ((status = thd_decoder_next(d, &f)) == THD_OK) {
        EXPECT(f.pcm && f.channels == 8 && f.sample_rate == 48000);
        ++frames;
        samples += f.samples;
        values += f.samples * f.channels;
    }
    EXPECT(status == THD_END_OF_STREAM);
    EXPECT(frames == 128 && samples == 5120 && values == 40960);
    thd_report r;
    thd_report_init_sized(&r, sizeof(r));
    EXPECT(r.struct_size == sizeof r);
    EXPECT(thd_decoder_get_report(d, &r) == THD_OK);
    EXPECT(r.struct_size == sizeof r && r.bytes_in == total && r.access_units == frames);
    EXPECT(r.outcome == THD_OUTCOME_CLEAN && r.substreams == 4);
    EXPECT(r.tail_unverified_units == frames && r.tail_unverified_samples == samples);
    return 0;
}

int main(int argc, char** argv) {
    EXPECT(argc == 2);
    thd_decoder* d = NULL;
    EXPECT(thd_decoder_create(NULL, &d) == THD_OK);
    int rc = legacy_client(d) || sizes(d) || decode(d, argv[1]);
    thd_decoder_destroy(d);
    return rc;
}
