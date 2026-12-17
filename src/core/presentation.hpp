// presentation.hpp - presentations and channel identification from
// major_sync_info (S1 Tables 4-19).
//
// A TrueHD stream can carry up to four presentations (2-, 6-, 8- and 16-ch).
// Decoding presentation P means decoding substreams 0..top(P) and outputting
// the matrix result of substream top(P).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "major_sync.hpp"

namespace thd {

enum class ChannelKind : uint8_t {
    // Loudspeaker feeds (S1 1.4 abbreviations)
    L, R, C, LFE, Ls, Rs, Lb, Rb, Tfl, Tfr, Tsl, Tsr, Tbl, Tbr, Lsc, Rsc, Cb, Tc, Lsd, Rsd,
    Lw, Rw, Tfc, LFE2,
    // 2-channel content types (S1 1.4, Table 4)
    Lt, Rt, Lbin, Rbin, Mono,
    // Intermediate Spatial Format (S1 Table 19), index 1-based
    IsfM, IsfU, IsfL,
    // Dynamic object (S1 4.4.10), index 1-based
    Object,
};

struct ChannelLabel {
    ChannelKind kind = ChannelKind::L;
    uint8_t index = 0; // for IsfM/IsfU/IsfL/Object
    bool operator==(const ChannelLabel&) const = default;
};

std::string to_string(ChannelLabel c);

enum class PresentationKind : uint8_t { Ch2 = 0, Ch6 = 1, Ch8 = 2, Ch16 = 3 };
const char* to_string(PresentationKind k) noexcept;

struct Presentation {
    PresentationKind kind = PresentationKind::Ch2;
    bool present = false;
    bool legal = true;              // substream_info combination permitted (Tables 14-16)
    unsigned top_substream = 0;     // decode 0..top, output top
    uint8_t substream_mask = 0;     // substreams named by S1 as carrying it
    bool copy = false;              // identical to a smaller presentation
    PresentationKind copy_of = PresentationKind::Ch2;
    std::vector<ChannelLabel> channels; // order of decoder output (S1)
    std::string content;            // Table 4/5/6/8/9 or Table 17 description
    unsigned dialogue_norm = 0;
    unsigned mix_level = 0;
    bool consistent = true;         // channel count consistent with other metadata
    std::string note;
};

// Describe all presentations signalled by a major sync. `mono_2ch` must be
// true when substream 0's restart header carries one channel (S1 says the
// 2-ch presentation carries 1 or 2 channels; only the restart header tells).
// sub1_channels is the restart channel count, or zero if unknown.
std::vector<Presentation> describe_presentations(const MajorSyncInfo& m, bool mono_2ch = false,
                                                 unsigned sub1_channels = 0);

// Channel labels of the 16-channel presentation per S1 4.4 / Tables 17-19.
std::vector<ChannelLabel> sixteen_ch_labels(const SixteenChMeaning& m);

} // namespace thd
