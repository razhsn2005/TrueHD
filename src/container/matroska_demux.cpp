#include "matroska_demux.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <string_view>

namespace matroska {
namespace {
constexpr uint32_t EBML = 0x1a45dfa3, Segment = 0x18538067, Info = 0x1549a966,
                   Tracks = 0x1654ae6b, Entry = 0xae, Audio = 0xe1, Cluster = 0x1f43b675,
                   Group = 0xa0, Block = 0xa1, Simple = 0xa3;
constexpr uint64_t MiB = 1 << 20, block_limit = 16 * MiB;

unsigned width(uint8_t b) { return std::countl_zero(b) + 1; }

uint64_t integer(Bytes bytes) {
    uint64_t v = 0;
    for (auto b : bytes)
        v = (v << 8) | b;
    return v;
}

uint64_t mask(unsigned n) { return (uint64_t{1} << (7 * n)) - 1; }

// RFC 9559 §10.3. Frames are contiguous, so after checking all boundaries
// we can pass one span to the elementary reader, including the implicit last frame.
bool unlace(Bytes& b) {
    if (b.size() < 4)
        return false;
    const unsigned mode = (b[2] >> 1) & 3;
    b = b.subspan(3);
    if (!mode)
        return true;
    const unsigned count = b.front() + 1;
    b = b.subspan(1);
    if (count < 2 || b.size() < count)
        return false;
    if (mode == 2)
        return b.size() % count == 0;

    uint64_t total = 0;
    int64_t size = 0;
    for (unsigned i = 1; i < count; ++i) {
        if (mode == 1) {
            size = 0;
            uint8_t part;
            do {
                if (b.empty())
                    return false;
                part = b.front();
                b = b.subspan(1);
                size += part;
            } while (part == 255);
        } else {
            if (b.empty())
                return false;
            const unsigned n = width(b.front());
            if (n > 8 || n > b.size())
                return false;
            const auto v = static_cast<int64_t>(integer(b.first(n)) & mask(n));
            size = i == 1 ? v : size + v - static_cast<int64_t>(mask(n) >> 1);
            b = b.subspan(n);
        }
        if (size <= 0 || (total += static_cast<uint64_t>(size)) >= b.size())
            return false;
    }
    return true;
}

bool level_one(uint32_t id) {
    return id == Cluster || id == Info || id == Tracks || id == 0x114d9b74 ||
           id == 0x1c53bb6b || id == 0x1941a469 || id == 0x1043a770 || id == 0x1254c367;
}
} // namespace

bool Demux::fail(const char* why) {
    message = std::string(why) + " at byte " + std::to_string(pos);
    return false;
}

bool Demux::close_master() {
    const auto id = stack.back().id;
    stack.pop_back();
    if (id == EBML) {
        if (!doctype)
            return fail("missing matroska DocType");
        document = true;
    } else if (id == Entry) {
        if (!entry.number)
            return fail("missing TrackNumber");
        if (choice.number == entry.number)
            return fail("duplicate selected TrackNumber");
        if (!choice.number && entry.type == 2 && entry.truehd &&
            (request ? request == entry.number : entry.enabled)) {
            if (entry.encoded)
                return fail("selected A_TRUEHD track uses unsupported ContentEncodings");
            choice = entry;
        }
    } else if (id == Tracks && !choice.number) {
        return fail(request ? "requested TrackNumber absent or not A_TRUEHD audio" :
                              "no enabled A_TRUEHD audio track");
    } else if (id == Group && !group_block) {
        return fail("BlockGroup missing Block");
    }
    return true;
}

bool Demux::begin(uint32_t id, uint64_t size, bool unknown) {
    if (!stack.empty() && stack.back().id == Cluster && stack.back().unknown &&
        (level_one(id) || id == Segment || id == EBML))
        stack.pop_back();
    const auto parent = stack.empty() ? 0 : stack.back().id;
    const auto limit = stack.empty() ? UINT64_MAX : stack.back().end;
    if (unknown && id != Segment && id != Cluster)
        return fail("illegal unknown element size");
    if (!unknown && size > limit - pos)
        return fail("element exceeds parent boundary");
    auto master = [&](uint64_t cap = UINT64_MAX) {
        if (size > cap)
            return fail("metadata exceeds size cap");
        stack.push_back({id, unknown ? limit : pos + size, unknown});
        return true;
    };
    if (!parent && !document && id != EBML)
        return fail("expected EBML header");
    if (!parent && document && id != Segment && id != 0xec && id != 0xbf)
        return fail("expected Matroska Segment");
    if (id == EBML)
        return (!parent && !document) ? master(65536) : fail("unexpected second EBML header");
    if (id == Segment) {
        if (parent || segment)
            return fail("multiple Segments unsupported");
        segment = true;
        return master();
    }
    if (level_one(id) && parent != Segment)
        return fail("misplaced Segment child");
    if (id == Info)
        return master(MiB);
    if (id == Tracks) {
        if (choice.number)
            return fail("duplicate Tracks");
        return master(16 * MiB);
    }
    if (id == Cluster)
        return choice.number ? master() : fail("Cluster before Tracks");
    if (parent == Tracks && id == Entry) {
        entry = {};
        return master();
    }
    if (parent == Entry && id == Audio)
        return master();
    if (id == Group) {
        if (parent != Cluster)
            return fail("misplaced BlockGroup");
        group_block = false;
        return master();
    }

    left = size;
    data.clear();
    if (id == Simple || id == Block) {
        if ((id == Simple && parent != Cluster) || (id == Block && parent != Group))
            return fail("misplaced Block");
        if (id == Block) {
            if (group_block)
                return fail("duplicate Block");
            group_block = true;
        }
        if (size < 5)
            return fail("short Block");
        probing = true;
        leaf = id;
    } else if ((parent == EBML && (id == 0x4282 || id == 0x42f2 || id == 0x42f3 ||
                                    id == 0x42f7 || id == 0x4285)) ||
               (parent == Info && id == 0x2ad7b1) ||
               (parent == Entry && (id == 0xd7 || id == 0x83 || id == 0xb9 || id == 0x86)) ||
               (parent == Audio && (id == 0xb5 || id == 0x9f || id == 0x6264))) {
        if (size > ((id == 0x4282 || id == 0x86) ? 256u : 8u))
            return fail("oversized metadata field");
        leaf = id;
    } else if (parent == Entry && id == 0x6d80) {
        entry.encoded = true;
    } else if (parent == Entry && id == 0x63a2) {
        entry.codec_private = true;
    }
    return true;
}

bool Demux::consume(std::vector<uint8_t>& output) {
    if (!leaf)
        return true;
    if (leaf == Simple || leaf == Block) {
        Bytes b(data);
        if (!unlace(b))
            return fail("invalid Block header or lace sizes");
        output.insert(output.end(), b.begin(), b.end());
        return true;
    }
    if (leaf == 0x4282 || leaf == 0x86) {
        std::string_view s(reinterpret_cast<const char*>(data.data()), data.size());
        while (!s.empty() && s.back() == 0)
            s.remove_suffix(1);
        if (leaf == 0x86)
            entry.truehd = s == "A_TRUEHD";
        else if (doctype || s != "matroska")
            return fail("expected matroska DocType");
        else
            doctype = true;
        return true;
    }
    const auto v = integer(data);
    switch (leaf) {
    case 0x42f2:
        if (v != 4) return fail("Matroska requires EBMLMaxIDLength 4");
        break;
    case 0x42f3:
        if (!v || v > 8) return fail("invalid EBMLMaxSizeLength");
        max_size = static_cast<unsigned>(v);
        break;
    case 0x42f7:
        if (v != 1) return fail("unsupported EBMLReadVersion");
        break;
    case 0x4285:
        if (!v || v > 4) return fail("unsupported DocTypeReadVersion");
        break;
    case 0x2ad7b1:
        if (!v) return fail("invalid TimestampScale");
        scale = v;
        break;
    case 0xd7:
        if (!v || entry.number) return fail("invalid TrackNumber");
        entry.number = v;
        break;
    case 0x83: entry.type = v; break;
    case 0xb9: entry.enabled = v != 0; break;
    case 0x9f: entry.channels = v; break;
    case 0x6264: entry.depth = v; break;
    case 0xb5:
        if (data.size() != 4 && data.size() != 8) return fail("invalid SamplingFrequency");
        entry.rate = data.size() == 4 ? std::bit_cast<float>(static_cast<uint32_t>(v)) : std::bit_cast<double>(v);
        if (!std::isfinite(entry.rate) || entry.rate <= 0) return fail("invalid SamplingFrequency");
        break;
    }
    return true;
}

bool Demux::push(Bytes input, std::vector<uint8_t>& output) {
    if (!message.empty() || done)
        return false;
    for (;;) {
        if (left) {
            if (input.empty())
                return true;
            // Only retain the track VINT until the destination is known.
            const auto n = probing ? 1 : std::min<uint64_t>(left, input.size());
            if (leaf)
                data.insert(data.end(), input.begin(), input.begin() + n);
            pos += n;
            left -= n;
            input = input.subspan(n);
            if (probing) {
                const unsigned len = width(data.front());
                if (len > 8 || len + 4 > data.size() + left)
                    return fail("invalid Block track header");
                if (data.size() == len) {
                    const auto number = integer(data) & mask(len);
                    if (!number)
                        return fail("zero Block TrackNumber");
                    if (number != choice.number)
                        leaf = 0;
                    else if (left + len > block_limit)
                        return fail("selected Block exceeds size cap");
                    probing = false;
                    data.clear();
                }
            }
            if (!left && !consume(output))
                return false;
            continue;
        }
        while (!stack.empty() && pos == stack.back().end) {
            if (!header.empty())
                return fail("truncated element header at parent boundary");
            if (!close_master())
                return false;
        }
        if (input.empty())
            return true;
        if (segment && stack.empty())
            return fail("trailing bytes after Segment");
        header.push_back(input.front());
        input = input.subspan(1);
        ++pos;
        const unsigned ids = width(header.front());
        if (ids > 4)
            return fail("invalid EBML ID width");
        if (header.size() <= ids)
            continue;
        const unsigned sizes = width(header[ids]);
        if (sizes > (document ? max_size : 8))
            return fail("invalid EBML size width");
        if (header.size() < ids + sizes)
            continue;
        const auto id = static_cast<uint32_t>(integer(Bytes(header).first(ids)));
        const auto value = id & mask(ids);
        if (value == mask(ids) || (ids > 1 && value < mask(ids - 1)))
            return fail("invalid EBML ID");
        const auto size = integer(Bytes(header).subspan(ids)) & mask(sizes);
        header.clear();
        leaf = 0; // skip by default, even for large attachments or CodecPrivate
        if (!begin(id, size, size == mask(sizes)) || (!left && !consume(output)))
            return false;
    }
}

bool Demux::finish() {
    if (!message.empty())
        return false;
    done = true;
    if (left || !header.empty())
        return fail("truncated element or Block");
    for (const auto& m : stack)
        if (!m.unknown)
            return fail("truncated container");
    if (!segment || !choice.number)
        return fail("missing Segment or A_TRUEHD Tracks");
    return true;
}
} // namespace matroska
