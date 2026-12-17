#include "presentation.hpp"

namespace thd {

namespace {

constexpr const char* kKindNames[] = {
    "L", "R", "C", "LFE", "Ls", "Rs", "Lb", "Rb", "Tfl", "Tfr", "Tsl", "Tsr", "Tbl", "Tbr", "Lsc", "Rsc",
    "Cb", "Tc", "Lsd", "Rsd", "Lw", "Rw", "Tfc", "LFE2", "Lt", "Rt", "Lbin", "Rbin", "Mono",
    "M", "U", "Lz", "Obj"};

using K = ChannelKind;

void push(std::vector<ChannelLabel>& v, K k, uint8_t idx = 0) { v.push_back({k, idx}); }

// 2-channel content (Table 4 / Table 5 / Table 8 share the coding).
const char* two_ch_content(unsigned mod) {
    static constexpr const char* n[] = {"Stereo", "Lt/Rt", "Lbin/Rbin", "Mono"};
    return n[mod & 3];
}
void two_ch_labels(std::vector<ChannelLabel>& v, unsigned mod, bool mono) {
    if (mono) {
        push(v, K::Mono);
        return;
    }
    switch (mod & 3) {
    case 0: push(v, K::L); push(v, K::R); break;
    case 1: push(v, K::Lt); push(v, K::Rt); break;
    case 2: push(v, K::Lbin); push(v, K::Rbin); break;
    default: push(v, K::Mono); push(v, K::Mono); break; // mono carried identically in L and R
    }
}

// Table 6 / Table 9.
const char* surround_content(unsigned mod) {
    static constexpr const char* n[] = {"not indicated",
                                        "not Dolby Surround EX / Pro Logic IIx / IIz encoded",
                                        "Dolby Surround EX / Pro Logic IIx encoded",
                                        "Dolby Pro Logic IIz encoded"};
    return n[mod & 3];
}

// Table 7.
void six_ch_labels(std::vector<ChannelLabel>& v, unsigned a) {
    if (a & 0x01) { push(v, K::L); push(v, K::R); }
    if (a & 0x02) push(v, K::C);
    if (a & 0x04) push(v, K::LFE);
    if (a & 0x08) { push(v, K::Ls); push(v, K::Rs); }
    if (a & 0x10) { push(v, K::Tfl); push(v, K::Tfr); }
}

// Tables 10 and 11.
void eight_ch_labels(std::vector<ChannelLabel>& v, unsigned a, bool alt, bool& reserved_used) {
    if (a & 0x0001) { push(v, K::L); push(v, K::R); }
    if (a & 0x0002) push(v, K::C);
    if (a & 0x0004) push(v, K::LFE);
    if (a & 0x0008) { push(v, K::Ls); push(v, K::Rs); }
    if (alt) {
        if (a & 0x0010) { push(v, K::Tsl); push(v, K::Tsr); }
        reserved_used = (a & 0x1FE0) != 0;
        return;
    }
    if (a & 0x0010) { push(v, K::Tfl); push(v, K::Tfr); }
    if (a & 0x0020) { push(v, K::Lsc); push(v, K::Rsc); }
    if (a & 0x0040) { push(v, K::Lb); push(v, K::Rb); }
    if (a & 0x0080) push(v, K::Cb);
    if (a & 0x0100) push(v, K::Tc);
    if (a & 0x0200) { push(v, K::Lsd); push(v, K::Rsd); }
    if (a & 0x0400) { push(v, K::Lw); push(v, K::Rw); }
    if (a & 0x0800) push(v, K::Tfc);
    if (a & 0x1000) push(v, K::LFE2);
}

bool has_surrounds(const std::vector<ChannelLabel>& v) {
    for (auto c : v)
        if (c.kind == K::Ls)
            return true;
    return false;
}

} // namespace

std::string to_string(ChannelLabel c) {
    std::string s = kKindNames[static_cast<unsigned>(c.kind)];
    if (c.kind == K::IsfM || c.kind == K::IsfU || c.kind == K::IsfL || c.kind == K::Object)
        s += std::to_string(c.index);
    if (c.kind == K::IsfL)
        s = "L" + std::to_string(c.index); // ISF lower layer, distinct from loudspeaker L
    return s;
}

const char* to_string(PresentationKind k) noexcept {
    switch (k) {
    case PresentationKind::Ch2: return "2-ch";
    case PresentationKind::Ch6: return "6-ch";
    case PresentationKind::Ch8: return "8-ch";
    case PresentationKind::Ch16: return "16-ch";
    }
    return "?";
}

std::vector<ChannelLabel> sixteen_ch_labels(const SixteenChMeaning& m) {
    std::vector<ChannelLabel> v;
    if (m.dyn_object_only) {
        if (m.lfe_present)
            push(v, K::LFE);
        const unsigned n = m.dynamic_object_count();
        for (unsigned i = 1; i <= n; ++i)
            push(v, K::Object, static_cast<uint8_t>(i));
        return v;
    }
    if (m.content_description & 0x1) {
        if (m.lfe_only) {
            push(v, K::LFE);
        } else {
            const unsigned a = m.channel_assignment; // Table 18
            if (a & 0x001) { push(v, K::L); push(v, K::R); }
            if (a & 0x002) push(v, K::C);
            if (a & 0x004) push(v, K::LFE);
            if (a & 0x008) { push(v, K::Ls); push(v, K::Rs); }
            if (a & 0x010) { push(v, K::Lb); push(v, K::Rb); }
            if (a & 0x020) { push(v, K::Tfl); push(v, K::Tfr); }
            if (a & 0x040) { push(v, K::Tsl); push(v, K::Tsr); }
            if (a & 0x080) { push(v, K::Tbl); push(v, K::Tbr); }
            if (a & 0x100) { push(v, K::Lw); push(v, K::Rw); }
            if (a & 0x200) push(v, K::LFE2);
        }
    }
    if (m.content_description & 0x2) { // Table 19, M.U.L.Z. order
        unsigned nm = 0, nu = 0, nl = 0;
        switch (m.intermediate_spatial_format) {
        case 2: nm = 7; nu = 3; break;
        case 3: nm = 9; nu = 5; break;
        case 4: nm = 7; nu = 5; nl = 3; break;
        default: break; // reserved
        }
        for (unsigned i = 1; i <= nm; ++i) push(v, K::IsfM, static_cast<uint8_t>(i));
        for (unsigned i = 1; i <= nu; ++i) push(v, K::IsfU, static_cast<uint8_t>(i));
        for (unsigned i = 1; i <= nl; ++i) push(v, K::IsfL, static_cast<uint8_t>(i));
    }
    if (m.content_description & 0x4) {
        const unsigned n = m.dynamic_object_count();
        for (unsigned i = 1; i <= n; ++i)
            push(v, K::Object, static_cast<uint8_t>(i));
    }
    return v;
}

std::vector<Presentation> describe_presentations(const MajorSyncInfo& m, bool mono_2ch, unsigned sub1_channels) {
    std::vector<Presentation> out(4);
    const FormatInfo& f = m.format_info;
    const ChannelMeaning& cm = m.channel_meaning;
    const unsigned si = m.substream_info;
    const unsigned subs = m.substreams;

    // 2-ch: always substream 0.
    Presentation& p2 = out[0];
    p2.kind = PresentationKind::Ch2;
    p2.present = subs >= 1;
    p2.top_substream = 0;
    p2.substream_mask = 0x1;
    two_ch_labels(p2.channels, f.presentation_channel_modifier_2ch, mono_2ch);
    p2.content = mono_2ch ? "Mono (1 channel)" : two_ch_content(f.presentation_channel_modifier_2ch);
    p2.dialogue_norm = cm.dialogue_norm_2ch;
    p2.mix_level = cm.mix_level_2ch;

    // 6-ch, Table 14.
    Presentation& p6 = out[1];
    p6.kind = PresentationKind::Ch6;
    p6.dialogue_norm = cm.dialogue_norm_6ch;
    p6.mix_level = cm.mix_level_6ch;
    switch ((si >> 2) & 3) {
    case 0: p6.legal = false; p6.note = "substream_info bits 3-2 = 00 (illegal)"; break;
    case 1: p6.copy = true; p6.copy_of = PresentationKind::Ch2; p6.top_substream = 0; p6.substream_mask = 0x1; break;
    case 2: p6.top_substream = 1; p6.substream_mask = 0x2; break;
    case 3: p6.top_substream = 1; p6.substream_mask = 0x3; break;
    }
    if (p6.copy) {
        p6.channels = p2.channels;
        p6.content = "copy of 2-ch presentation";
    } else {
        six_ch_labels(p6.channels, f.presentation_channel_assignment_6ch);
        p6.content = (p6.channels.size() == 2) ? two_ch_content(f.presentation_channel_modifier_6ch)
                     : has_surrounds(p6.channels) ? surround_content(f.presentation_channel_modifier_6ch)
                                                  : "";
        if (p6.channels.size() > 6) {
            p6.consistent = false;
            p6.note = "6ch_presentation_channel_assignment allocates more than six channels";
        }
    }
    p6.present = p6.legal && subs > p6.top_substream;

    // 8-ch, Table 15.
    Presentation& p8 = out[2];
    p8.kind = PresentationKind::Ch8;
    p8.dialogue_norm = cm.dialogue_norm_8ch;
    p8.mix_level = cm.mix_level_8ch;
    switch ((si >> 4) & 7) {
    case 0: p8.legal = false; p8.note = "substream_info bits 6-4 = 000 (illegal)"; break;
    case 1: p8.copy = true; p8.copy_of = PresentationKind::Ch2; p8.top_substream = 0; p8.substream_mask = 0x1; break;
    case 2: p8.copy = true; p8.copy_of = PresentationKind::Ch6; p8.top_substream = 1; p8.substream_mask = 0x2; break;
    case 3: p8.copy = true; p8.copy_of = PresentationKind::Ch6; p8.top_substream = 1; p8.substream_mask = 0x3; break;
    case 4: p8.top_substream = 2; p8.substream_mask = 0x4; break;
    case 5: p8.top_substream = 2; p8.substream_mask = 0x5; break;
    case 6: p8.top_substream = 2; p8.substream_mask = 0x6; break;
    case 7: p8.top_substream = 2; p8.substream_mask = 0x7; break;
    }
    if (p8.copy) {
        // FFmpeg 4.0/4.1: Table 7 has no Cb bit. Accept the extra
        // rear center in the copy's Table 10 only when the count agrees.
        const auto a = f.presentation_channel_assignment_6ch;
        if (p8.copy_of == PresentationKind::Ch6 && p6.present && !p6.copy &&
            !m.flags_bit11_8ch_alt_table() && (a == 3 || a == 7) &&
            f.presentation_channel_assignment_8ch == (a | 0x80) &&
            sub1_channels == p6.channels.size() + 1)
            push(p6.channels, K::Cb);
        p8.channels = (p8.copy_of == PresentationKind::Ch2) ? p2.channels : p6.channels;
        p8.content = std::string("copy of ") + to_string(p8.copy_of) + " presentation";
    } else {
        bool reserved_used = false;
        eight_ch_labels(p8.channels, f.presentation_channel_assignment_8ch, m.flags_bit11_8ch_alt_table(),
                        reserved_used);
        p8.content = (p8.channels.size() == 2) ? two_ch_content(f.presentation_channel_modifier_8ch)
                     : has_surrounds(p8.channels) ? surround_content(f.presentation_channel_modifier_8ch)
                                                  : "";
        if (reserved_used) {
            p8.consistent = false;
            p8.note = "reserved bits of Table 11 set";
        }
        if (p8.channels.size() > 8) {
            p8.consistent = false;
            p8.note = "8ch_presentation_channel_assignment allocates more than eight channels";
        }
    }
    p8.present = p8.legal && subs > p8.top_substream;

    // 16-ch, Tables 13 and 16.
    Presentation& p16 = out[3];
    p16.kind = PresentationKind::Ch16;
    p16.present = (si & 0x80) && subs >= 4;
    p16.top_substream = 3;
    static constexpr uint8_t masks[4] = {0x8, 0xC, 0xE, 0xF};
    p16.substream_mask = masks[m.extended_substream_info & 3];
    if (si & 0x80) {
        if (subs > 3) {
            // Table 16 restrictions.
            const unsigned b64 = (si >> 4) & 7, b32 = (si >> 2) & 3;
            bool ok = true;
            switch (m.extended_substream_info) {
            case 0: ok = b64 >= 4 && b32 >= 1; break;
            case 1: ok = b64 == 4 && (b32 == 2 || b32 == 3); break;
            case 2: ok = b64 == 6 && b32 == 2; break;
            case 3: ok = b64 == 7 && b32 == 3; break;
            }
            if (!ok) {
                p16.legal = false;
                p16.note = "substream_info not permitted for this extended_substream_info (Table 16)";
            }
        }
        if (m.sixteen_ch) {
            const SixteenChMeaning& s = *m.sixteen_ch;
            p16.channels = sixteen_ch_labels(s);
            p16.dialogue_norm = s.dialogue_norm;
            p16.mix_level = s.mix_level;
            static constexpr const char* cd[8] = {
                "illegal", "loudspeaker feeds", "intermediate spatial format",
                "loudspeaker feeds + intermediate spatial format", "reserved",
                "loudspeaker feeds + dynamic objects", "intermediate spatial format + dynamic objects",
                "loudspeaker feeds + intermediate spatial format + dynamic objects"};
            p16.content = s.dyn_object_only ? (s.lfe_present ? "LFE + dynamic objects" : "dynamic objects only")
                                            : (s.content_description < 8 ? cd[s.content_description] : "reserved");
            if (p16.channels.size() != s.channel_count()) {
                p16.consistent = false;
                p16.note = "channel assignment fields describe " + std::to_string(p16.channels.size()) +
                           " channels but 16ch_channel_count is " + std::to_string(s.channel_count());
            }
        } else {
            p16.consistent = false;
            p16.note = "16-ch presentation signalled but 16ch_channel_meaning absent";
        }
    }
    return out;
}

} // namespace thd
