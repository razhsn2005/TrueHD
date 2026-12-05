/*
 * thd_decode_example.c - minimal C17 client of the thd decoder API.
 *
 *   thd_decode_example <input.thd> [presentation: best8|best|2|6|8|16] [out.raw]
 *
 * Decodes a TrueHD elementary stream, prints the stream layout and a report,
 * and optionally writes raw interleaved signed 32-bit little-endian PCM
 * (24-bit samples MSB-aligned). Exit status: 0 decoded, 1 error, 77 input
 * missing (used by the test suite to mark the test as skipped).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "thd/thd.h"

static int parse_choice(const char* s) {
    if (!strcmp(s, "best8")) return THD_PRESENTATION_BEST8;
    if (!strcmp(s, "best")) return THD_PRESENTATION_BEST;
    if (!strcmp(s, "2")) return THD_PRESENTATION_2CH;
    if (!strcmp(s, "6")) return THD_PRESENTATION_6CH;
    if (!strcmp(s, "8")) return THD_PRESENTATION_8CH;
    if (!strcmp(s, "16")) return THD_PRESENTATION_16CH;
    return -1;
}

static void write_s32le(FILE* f, const int32_t* pcm, size_t n) {
    unsigned char b[4];
    for (size_t i = 0; i < n; ++i) {
        const uint32_t u = (uint32_t)pcm[i] << 8;
        b[0] = (unsigned char)u;
        b[1] = (unsigned char)(u >> 8);
        b[2] = (unsigned char)(u >> 16);
        b[3] = (unsigned char)(u >> 24);
        fwrite(b, 1, 4, f);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <input.thd> [best8|best|2|6|8|16] [out.raw]\n", argv[0]);
        return 1;
    }
    FILE* in = fopen(argv[1], "rb");
    if (!in) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 77;
    }
    FILE* out = NULL;
    if (argc > 3 && !(out = fopen(argv[3], "wb"))) {
        fprintf(stderr, "cannot create %s\n", argv[3]);
        fclose(in);
        return 1;
    }

    printf("%s (version 0x%06x)\n", thd_version_string(), (unsigned)thd_version());

    thd_decoder_options opt;
    thd_decoder_options_init(&opt);
    if (argc > 2 && (opt.presentation = parse_choice(argv[2])) < 0) {
        fprintf(stderr, "bad presentation %s\n", argv[2]);
        fclose(in);
        return 1;
    }

    thd_decoder* dec = NULL;
    thd_status st = thd_decoder_create(&opt, &dec);
    if (st != THD_OK) {
        fprintf(stderr, "create failed: %s\n", thd_status_string(st));
        fclose(in);
        return 1;
    }

    thd_frame frame;
    thd_frame_init(&frame);
    unsigned char buf[16384];
    uint64_t frames = 0, samples = 0, flagged = 0;
    int64_t checksum = 0;
    int printed_layout = 0, eof = 0, rc = 0;
    for (;;) {
        st = thd_decoder_next(dec, &frame);
        if (st == THD_OK) {
            if (!printed_layout) {
                printf("presentation %d: %u channels at %u Hz, %u-bit samples:", (int)frame.presentation_kind,
                       (unsigned)frame.channels, (unsigned)frame.sample_rate, (unsigned)frame.bits_per_sample);
                for (uint32_t c = 0; c < frame.channels; ++c)
                    printf(" %s", thd_decoder_channel_label(dec, c));
                printf("\n");
                printed_layout = 1;
            }
            ++frames;
            samples += frame.samples;
            if (frame.flags & (THD_FRAME_CONCEALED | THD_FRAME_GAP_FILL | THD_FRAME_DISCONTINUITY))
                ++flagged;
            for (size_t i = 0; i < (size_t)frame.samples * frame.channels; ++i)
                checksum += frame.pcm[i];
            if (out)
                write_s32le(out, frame.pcm, (size_t)frame.samples * frame.channels);
            continue;
        }
        if (st == THD_END_OF_STREAM)
            break;
        if (st != THD_NEED_MORE_DATA) {
            fprintf(stderr, "decode error: %s\n", thd_status_string(st));
            rc = 1;
            break;
        }
        if (eof)
            break;
        const size_t n = fread(buf, 1, sizeof buf, in);
        if (n)
            thd_decoder_push(dec, buf, n);
        else {
            eof = 1;
            thd_decoder_finish(dec);
        }
    }

    thd_report rep;
    thd_report_init(&rep);
    if (thd_decoder_get_report(dec, &rep) == THD_OK) {
        static const char* outcomes[] = {"clean", "warnings", "concealed", "LOSSLESS FAILURE"};
        printf("frames %llu, samples %llu, flagged frames %llu, checksum %lld\n", (unsigned long long)frames,
               (unsigned long long)samples, (unsigned long long)flagged, (long long)checksum);
        printf("access units %llu, lossless_check %llu compared / %llu failed, %u substream(s) unverified\n",
               (unsigned long long)rep.access_units, (unsigned long long)rep.lossless_compared,
               (unsigned long long)rep.lossless_failed, (unsigned)rep.substreams_lossless_unverified);
        printf("measured: peak needs %u bits, %u unused LSBs; outcome: %s\n", (unsigned)rep.measured_peak_bits,
               (unsigned)rep.measured_unused_lsbs, outcomes[rep.outcome & 3]);
        if (rep.no_stream) {
            printf("no TrueHD stream found\n");
            rc = 1;
        }
    }
    thd_decoder_destroy(dec);
    fclose(in);
    if (out)
        fclose(out);
    return rc;
}
