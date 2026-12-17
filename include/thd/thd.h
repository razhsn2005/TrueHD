/*
 * thd.h - public C API of the thd TrueHD (MLP) decoder.
 *
 * Plain C17 (also valid C++20). No C++ types or exceptions cross this
 * interface. See docs/C_API.md for a guide.
 *
 * OWNERSHIP AND LIFETIME
 *  - A thd_decoder is created by thd_decoder_create() and must be released
 *    with thd_decoder_destroy(). Handles are not thread-safe; use one handle
 *    per thread (distinct handles are independent).
 *  - Memory pointed to by thd_frame::pcm and strings returned by
 *    thd_decoder_channel_label() belong to the decoder. They stay valid until
 *    the next call to thd_decoder_next() or thd_decoder_destroy() on the same
 *    handle. Copy them if you need them longer.
 *  - Strings returned by thd_version_string() and thd_status_string() are
 *    static.
 *
 * VERSIONED STRUCTS
 *  - Every struct starts with struct_size. Set it to sizeof(the struct) (the
 *    *_init helpers do this). The library fills only the fields it knows and
 *    rejects sizes smaller than the first ABI version with
 *    THD_ERROR_STRUCT_SIZE.
 *
 * SAMPLE FORMAT
 *  - PCM is interleaved int32_t holding signed 24-bit-scale integers
 *    (range [-2^23, 2^23)), i.e. the decoder's exact reconstruction. Channel
 *    order is the order Dolby's bitstream description defines for the
 *    presentation (see thd_decoder_channel_label()).
 */
#ifndef THD_THD_H
#define THD_THD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(THD_SHARED)
#if defined(THD_BUILDING)
#define THD_API __declspec(dllexport)
#else
#define THD_API __declspec(dllimport)
#endif
#else
#define THD_API
#endif

#define THD_VERSION_MAJOR 0
#define THD_VERSION_MINOR 5
#define THD_VERSION_PATCH 1

typedef struct thd_decoder thd_decoder;

typedef enum thd_status {
    THD_OK = 0,
    THD_NEED_MORE_DATA = 1,                  /* push more input (or call thd_decoder_finish) */
    THD_END_OF_STREAM = 2,                   /* finished and fully drained */
    THD_ERROR_INVALID_ARGUMENT = -1,
    THD_ERROR_OUT_OF_MEMORY = -2,
    THD_ERROR_PRESENTATION_UNAVAILABLE = -3, /* requested presentation not in this stream */
    THD_ERROR_STRUCT_SIZE = -4,              /* struct_size not set or too small */
    THD_ERROR_INTERNAL = -5
} thd_status;

/* Which presentation thd_decoder_next() returns. */
typedef enum thd_presentation_choice {
    THD_PRESENTATION_BEST8 = 0, /* largest of the 2/6/8-channel presentations (default) */
    THD_PRESENTATION_BEST = 1,  /* largest including the 16-channel presentation */
    THD_PRESENTATION_2CH = 2,
    THD_PRESENTATION_6CH = 3,
    THD_PRESENTATION_8CH = 4,
    THD_PRESENTATION_16CH = 5   /* object/bed signals; decode not independently verified */
} thd_presentation_choice;

typedef enum thd_presentation_kind {
    THD_KIND_2CH = 0,
    THD_KIND_6CH = 1,
    THD_KIND_8CH = 2,
    THD_KIND_16CH = 3
} thd_presentation_kind;

typedef struct thd_decoder_options {
    uint32_t struct_size;
    int32_t presentation;    /* thd_presentation_choice */
    int32_t fill_gaps;       /* nonzero: fill audio lost to damage with silence (default 1) */
    double max_gap_seconds;  /* largest gap filled (default 10) */
} thd_decoder_options;

/* thd_frame::flags */
#define THD_FRAME_CONCEALED 0x01u         /* decoding failed; silence substituted */
#define THD_FRAME_GAP_FILL 0x02u          /* silence for access units lost to damage */
#define THD_FRAME_DISCONTINUITY 0x04u     /* timeline jumps before this frame (splice) */
#define THD_FRAME_OUTPUT_TIME_KNOWN 0x08u /* output_time is valid */
#define THD_FRAME_COPY 0x10u              /* presentation is signalled as a copy of a smaller one */

typedef struct thd_frame {
    uint32_t struct_size;
    uint32_t channels;
    uint32_t samples;            /* sample periods in this frame */
    uint32_t sample_rate;        /* Hz */
    uint32_t bits_per_sample;    /* always 24: value scale of pcm[] */
    int32_t presentation_kind;   /* thd_presentation_kind */
    uint32_t flags;              /* THD_FRAME_* */
    uint64_t access_unit_index;
    int64_t output_time;         /* sample periods (stream clock), if OUTPUT_TIME_KNOWN */
    int64_t discontinuity_samples; /* jump size, if DISCONTINUITY */
    const int32_t* pcm;          /* samples * channels values, owned by the decoder */
} thd_frame;

typedef enum thd_outcome {
    THD_OUTCOME_CLEAN = 0,
    THD_OUTCOME_WARNINGS = 1,         /* audio intact; junk, truncation or splices in input */
    THD_OUTCOME_CONCEALED = 2,        /* silence substituted for damaged or lost audio */
    THD_OUTCOME_LOSSLESS_FAILURE = 3  /* a lossless_check mismatched */
} thd_outcome;

typedef struct thd_report {
    uint32_t struct_size;
    uint64_t access_units;
    uint64_t bytes_in;
    uint64_t leading_bytes_skipped;  /* before the first decodable access unit */
    uint64_t damaged_bytes_skipped;  /* skipped after synchronisation (framing errors) */
    uint64_t resyncs;
    uint64_t truncated_tail_bytes;
    uint64_t check_word_failures;
    uint64_t segments_failed;
    uint64_t restart_crc_failures;
    uint64_t concealed_units;
    uint64_t gap_fills;
    uint64_t gap_samples;
    uint64_t discontinuities;
    uint64_t lossless_compared;      /* restart intervals whose lossless_check was compared */
    uint64_t lossless_failed;
    uint64_t lossless_unverifiable;  /* intervals that could not be compared */
    uint32_t substreams;
    uint32_t substreams_lossless_unverified; /* presentation substreams with no comparison at all */
    uint32_t measured_peak_bits;     /* selected presentation: bits needed by the peak, incl. sign */
    uint32_t measured_unused_lsbs;   /* selected presentation: low bits that were always zero */
    int32_t outcome;                 /* thd_outcome */
    int32_t no_stream;               /* nonzero: no Dolby TrueHD (FBA) stream found */
    int32_t presentation_missing;    /* nonzero: requested presentation not signalled */
    /* Added in 0.5.1. The final interval after the last restart header is
     * never covered by a lossless_check (format property): */
    uint64_t tail_unverified_units;
    uint64_t tail_unverified_samples;
} thd_report;

THD_API uint32_t thd_version(void);            /* (major << 16) | (minor << 8) | patch */
THD_API const char* thd_version_string(void);
THD_API const char* thd_status_string(thd_status status);

THD_API void thd_decoder_options_init(thd_decoder_options* options);
THD_API void thd_frame_init(thd_frame* frame);
/* The original symbol initializes only the 0.5.0 prefix. */
THD_API void thd_report_init(thd_report* report);
THD_API void thd_report_init_sized(thd_report* report, size_t size);
#define thd_report_init(report) thd_report_init_sized((report), sizeof(thd_report))

/* options may be NULL for defaults. On success *decoder receives a handle. */
THD_API thd_status thd_decoder_create(const thd_decoder_options* options, thd_decoder** decoder);
THD_API void thd_decoder_destroy(thd_decoder* decoder); /* NULL is allowed */

/* Feed input bytes (any chunk size); the data is copied. */
THD_API thd_status thd_decoder_push(thd_decoder* decoder, const uint8_t* data, size_t size);
/* Signal end of input; afterwards thd_decoder_next() drains to END_OF_STREAM. */
THD_API thd_status thd_decoder_finish(thd_decoder* decoder);

/* Retrieve the next frame: THD_OK (frame filled), THD_NEED_MORE_DATA,
 * THD_END_OF_STREAM or THD_ERROR_PRESENTATION_UNAVAILABLE. */
THD_API thd_status thd_decoder_next(thd_decoder* decoder, thd_frame* frame);

/* Label of channel `channel` of the most recent frame (e.g. "L", "LFE",
 * "Obj3"), or NULL if out of range. */
THD_API const char* thd_decoder_channel_label(const thd_decoder* decoder, uint32_t channel);

THD_API thd_status thd_decoder_get_report(const thd_decoder* decoder, thd_report* report);

#ifdef __cplusplus
}
#endif

#endif /* THD_THD_H */
