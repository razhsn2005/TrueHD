// thd_capi.cpp - C ABI over thd::Decoder. No exception may leave this file.
#include "thd/thd.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "decoder.hpp"

struct thd_decoder {
    explicit thd_decoder(const thd::DecoderOptions& o) : dec(o) {}
    thd::Decoder dec;
    thd::DecodedFrame frame;
    std::vector<std::string> labels;
};

namespace {

thd_status map_status(thd::Status s) noexcept {
    switch (s) {
    case thd::Status::Ok: return THD_OK;
    case thd::Status::NeedMoreData: return THD_NEED_MORE_DATA;
    case thd::Status::EndOfStream: return THD_END_OF_STREAM;
    case thd::Status::Unsupported: return THD_ERROR_PRESENTATION_UNAVAILABLE;
    default: return THD_ERROR_INTERNAL;
    }
}

// Minimum struct sizes of ABI version 1 (the first one).
constexpr std::size_t kMinOptions = sizeof(thd_decoder_options);
constexpr std::size_t kMinFrame = sizeof(thd_frame);
constexpr std::size_t kMinReport = 168; // 0.5.0, including trailing padding
constexpr std::size_t kReportEnd = offsetof(thd_report, presentation_missing)
                                 + sizeof(thd_report::presentation_missing);
static_assert((kReportEnd + alignof(thd_report) - 1) / alignof(thd_report)
              * alignof(thd_report) == kMinReport);
static_assert(offsetof(thd_report, tail_unverified_units) == kMinReport);

} // namespace

extern "C" {

uint32_t thd_version(void) {
    return (THD_VERSION_MAJOR << 16) | (THD_VERSION_MINOR << 8) | THD_VERSION_PATCH;
}

const char* thd_version_string(void) {
    return "thd 0.5.1 (independent Dolby TrueHD decoder; not affiliated with Dolby Laboratories)";
}

const char* thd_status_string(thd_status s) {
    switch (s) {
    case THD_OK: return "ok";
    case THD_NEED_MORE_DATA: return "need more data";
    case THD_END_OF_STREAM: return "end of stream";
    case THD_ERROR_INVALID_ARGUMENT: return "invalid argument";
    case THD_ERROR_OUT_OF_MEMORY: return "out of memory";
    case THD_ERROR_PRESENTATION_UNAVAILABLE: return "requested presentation not present in stream";
    case THD_ERROR_STRUCT_SIZE: return "struct_size not set or too small";
    case THD_ERROR_INTERNAL: return "internal error";
    }
    return "unknown status";
}

void thd_decoder_options_init(thd_decoder_options* o) {
    if (!o)
        return;
    std::memset(o, 0, sizeof *o);
    o->struct_size = sizeof *o;
    o->presentation = THD_PRESENTATION_BEST8;
    o->fill_gaps = 1;
    o->max_gap_seconds = 10.0;
}

void thd_frame_init(thd_frame* f) {
    if (!f)
        return;
    std::memset(f, 0, sizeof *f);
    f->struct_size = sizeof *f;
}

void (thd_report_init)(thd_report* r) {
    thd_report_init_sized(r, kMinReport);
}

void thd_report_init_sized(thd_report* r, size_t size) {
    if (!r || !size)
        return;
    std::memset(r, 0, size);
    if (size >= sizeof r->struct_size && size <= UINT32_MAX)
        r->struct_size = static_cast<uint32_t>(size);
}

thd_status thd_decoder_create(const thd_decoder_options* o, thd_decoder** out) {
    if (!out)
        return THD_ERROR_INVALID_ARGUMENT;
    *out = nullptr;
    thd::DecoderOptions opt;
    if (o) {
        if (o->struct_size < kMinOptions)
            return THD_ERROR_STRUCT_SIZE;
        switch (o->presentation) {
        case THD_PRESENTATION_BEST8: opt.presentation = thd::PresentationChoice::Best8; break;
        case THD_PRESENTATION_BEST: opt.presentation = thd::PresentationChoice::Best; break;
        case THD_PRESENTATION_2CH: opt.presentation = thd::PresentationChoice::Ch2; break;
        case THD_PRESENTATION_6CH: opt.presentation = thd::PresentationChoice::Ch6; break;
        case THD_PRESENTATION_8CH: opt.presentation = thd::PresentationChoice::Ch8; break;
        case THD_PRESENTATION_16CH: opt.presentation = thd::PresentationChoice::Ch16; break;
        default: return THD_ERROR_INVALID_ARGUMENT;
        }
        if (!(o->max_gap_seconds >= 0.0)) // also rejects NaN
            return THD_ERROR_INVALID_ARGUMENT;
        opt.fill_gaps = o->fill_gaps != 0;
        opt.max_gap_seconds = o->max_gap_seconds;
    }
    try {
        *out = new thd_decoder(opt);
    } catch (const std::bad_alloc&) {
        return THD_ERROR_OUT_OF_MEMORY;
    } catch (...) {
        return THD_ERROR_INTERNAL;
    }
    return THD_OK;
}

void thd_decoder_destroy(thd_decoder* d) {
    delete d;
}

thd_status thd_decoder_push(thd_decoder* d, const uint8_t* data, size_t size) {
    if (!d || (!data && size))
        return THD_ERROR_INVALID_ARGUMENT;
    try {
        if (size)
            d->dec.push(std::span<const uint8_t>(data, size));
    } catch (const std::bad_alloc&) {
        return THD_ERROR_OUT_OF_MEMORY;
    } catch (...) {
        return THD_ERROR_INTERNAL;
    }
    return THD_OK;
}

thd_status thd_decoder_finish(thd_decoder* d) {
    if (!d)
        return THD_ERROR_INVALID_ARGUMENT;
    d->dec.finish();
    return THD_OK;
}

thd_status thd_decoder_next(thd_decoder* d, thd_frame* f) {
    if (!d || !f)
        return THD_ERROR_INVALID_ARGUMENT;
    if (f->struct_size < kMinFrame)
        return THD_ERROR_STRUCT_SIZE;
    try {
        const thd::Status s = d->dec.next(d->frame);
        if (s != thd::Status::Ok)
            return map_status(s);
        const thd::DecodedFrame& fr = d->frame;
        d->labels.clear();
        for (const auto& l : fr.labels)
            d->labels.push_back(thd::to_string(l));
        const uint32_t size = f->struct_size;
        std::memset(f, 0, sizeof *f);
        f->struct_size = size;
        f->channels = fr.channels;
        f->samples = fr.samples;
        f->sample_rate = fr.sample_rate;
        f->bits_per_sample = 24;
        f->presentation_kind = static_cast<int32_t>(fr.presentation);
        f->flags = (fr.concealed ? THD_FRAME_CONCEALED : 0u) | (fr.gap_fill ? THD_FRAME_GAP_FILL : 0u) |
                   (fr.discontinuity ? THD_FRAME_DISCONTINUITY : 0u) |
                   (fr.output_time_known ? THD_FRAME_OUTPUT_TIME_KNOWN : 0u) | (fr.copy ? THD_FRAME_COPY : 0u);
        f->access_unit_index = fr.index;
        f->output_time = fr.output_time;
        f->discontinuity_samples = fr.discontinuity_samples;
        f->pcm = fr.pcm.empty() ? nullptr : fr.pcm.data();
        return THD_OK;
    } catch (const std::bad_alloc&) {
        return THD_ERROR_OUT_OF_MEMORY;
    } catch (...) {
        return THD_ERROR_INTERNAL;
    }
}

const char* thd_decoder_channel_label(const thd_decoder* d, uint32_t channel) {
    if (!d || channel >= d->labels.size())
        return nullptr;
    return d->labels[channel].c_str();
}

thd_status thd_decoder_get_report(const thd_decoder* d, thd_report* r) {
    if (!d || !r)
        return THD_ERROR_INVALID_ARGUMENT;
    if (r->struct_size < kMinReport)
        return THD_ERROR_STRUCT_SIZE;
    try {
        const thd::DecoderReport x = d->dec.report();
        const uint32_t size = r->struct_size;
        std::memset(r, 0, std::min<std::size_t>(size, sizeof *r));
        r->struct_size = size;
        r->access_units = x.units;
        r->bytes_in = x.bytes_in;
        r->leading_bytes_skipped = x.leading_bytes_skipped;
        r->damaged_bytes_skipped = x.damaged_bytes_skipped;
        r->resyncs = x.resyncs;
        r->truncated_tail_bytes = x.truncated_tail_bytes;
        r->check_word_failures = x.check_word_failures;
        r->segments_failed = x.segments_failed;
        r->restart_crc_failures = x.restart_crc_failures;
        r->concealed_units = x.concealed_units;
        r->gap_fills = x.gap_fills;
        r->gap_samples = x.gap_samples;
        r->discontinuities = x.discontinuities;
        r->lossless_compared = x.lossless_compared;
        r->lossless_failed = x.lossless_failed;
        r->lossless_unverifiable = x.lossless_unverifiable;
        r->substreams = x.substreams;
        r->substreams_lossless_unverified = x.substreams_lossless_unverified;
        r->measured_peak_bits = x.measured_peak_bits;
        r->measured_unused_lsbs = x.measured_unused_lsbs;
        switch (x.outcome()) {
        case thd::DecodeOutcome::Clean: r->outcome = THD_OUTCOME_CLEAN; break;
        case thd::DecodeOutcome::Warnings: r->outcome = THD_OUTCOME_WARNINGS; break;
        case thd::DecodeOutcome::Concealed: r->outcome = THD_OUTCOME_CONCEALED; break;
        case thd::DecodeOutcome::LosslessFailure: r->outcome = THD_OUTCOME_LOSSLESS_FAILURE; break;
        }
        r->no_stream = x.no_stream ? 1 : 0;
        r->presentation_missing = x.presentation_missing ? 1 : 0;
        if (size >= offsetof(thd_report, tail_unverified_samples) + sizeof(uint64_t)) {
            r->tail_unverified_units = x.tail_unverified_units;
            r->tail_unverified_samples = x.tail_unverified_samples;
        }
        return THD_OK;
    } catch (...) {
        return THD_ERROR_INTERNAL;
    }
}

} // extern "C"
