// The C API, used from C++20: decodes through the C ABI and compares with the
// C++ decoder bit-exactly.
#include <cstring>
#include <string>
#include <vector>

#include "decoder.hpp"
#include "thd/thd.h"
#include "thd_test.hpp"
#include "vectors.hpp"

TEST_CASE("capi", "decode_matches_cxx_decoder") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("atmos.thd"), data))
        SKIP("atmos.thd missing");
    for (int choice : {THD_PRESENTATION_BEST8, THD_PRESENTATION_2CH, THD_PRESENTATION_16CH}) {
        thd_decoder_options opt;
        thd_decoder_options_init(&opt);
        opt.presentation = choice;
        thd_decoder* d = nullptr;
        REQUIRE(thd_decoder_create(&opt, &d) == THD_OK);
        // feed in odd-sized chunks
        std::vector<int32_t> pcm;
        std::vector<std::string> labels;
        thd_frame f;
        thd_frame_init(&f);
        std::size_t off = 0;
        unsigned channels = 0;
        for (;;) {
            const thd_status s = thd_decoder_next(d, &f);
            if (s == THD_OK) {
                if (!channels) {
                    channels = f.channels;
                    for (uint32_t c = 0; c < f.channels; ++c)
                        labels.emplace_back(thd_decoder_channel_label(d, c));
                }
                pcm.insert(pcm.end(), f.pcm, f.pcm + static_cast<std::size_t>(f.samples) * f.channels);
                CHECK_EQ(f.bits_per_sample, 24u);
                CHECK_EQ(f.sample_rate, 48000u);
                CHECK((f.flags & THD_FRAME_OUTPUT_TIME_KNOWN) != 0);
                continue;
            }
            if (s == THD_END_OF_STREAM)
                break;
            REQUIRE(s == THD_NEED_MORE_DATA);
            if (off >= data.size()) {
                thd_decoder_finish(d);
                continue;
            }
            const std::size_t n = std::min<std::size_t>(997, data.size() - off);
            REQUIRE(thd_decoder_push(d, data.data() + off, n) == THD_OK);
            off += n;
        }
        thd_report r;
        thd_report_init(&r);
        REQUIRE(thd_decoder_get_report(d, &r) == THD_OK);
        CHECK_EQ(r.access_units, 128u);
        CHECK_EQ(r.outcome, THD_OUTCOME_CLEAN);
        CHECK_EQ(r.substreams, 4u);
        CHECK(r.substreams_lossless_unverified > 0); // single restart interval: honestly unverified
        CHECK_EQ(r.tail_unverified_units, 128u);
        CHECK_EQ(r.tail_unverified_samples, 5120u);
        thd_decoder_destroy(d);

        thd::DecoderOptions o;
        o.presentation = choice == THD_PRESENTATION_BEST8 ? thd::PresentationChoice::Best8
                         : choice == THD_PRESENTATION_2CH ? thd::PresentationChoice::Ch2
                                                          : thd::PresentationChoice::Ch16;
        thd::Decoder ref(o);
        ref.push(data);
        ref.finish();
        thd::DecodedFrame fr;
        std::vector<int32_t> expect;
        std::vector<std::string> expect_labels;
        while (ref.next(fr) == thd::Status::Ok) {
            if (expect_labels.empty())
                for (auto& l : fr.labels)
                    expect_labels.push_back(thd::to_string(l));
            expect.insert(expect.end(), fr.pcm.begin(), fr.pcm.end());
        }
        CHECK(pcm == expect);
        CHECK(labels == expect_labels);
    }
}

TEST_CASE("capi", "unavailable_presentation") {
    std::vector<unsigned char> data;
    if (!thdtest::read_file(thdtest::vector_path("truehd_5.1.raw"), data))
        SKIP("truehd_5.1.raw missing");
    thd_decoder_options opt;
    thd_decoder_options_init(&opt);
    opt.presentation = THD_PRESENTATION_16CH;
    thd_decoder* d = nullptr;
    REQUIRE(thd_decoder_create(&opt, &d) == THD_OK);
    thd_decoder_push(d, data.data(), data.size());
    thd_decoder_finish(d);
    thd_frame f;
    thd_frame_init(&f);
    CHECK(thd_decoder_next(d, &f) == THD_ERROR_PRESENTATION_UNAVAILABLE);
    thd_report r;
    thd_report_init(&r);
    thd_decoder_get_report(d, &r);
    CHECK_EQ(r.presentation_missing, 1);
    thd_decoder_destroy(d);
}
