#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace matroska {
using Bytes = std::span<const uint8_t>;
struct Track {
    uint64_t number = 0, type = 0, channels = 0, depth = 0;
    double rate = 0;
    bool enabled = true, truehd = false, encoded = false, codec_private = false;
};

// Append validated elementary payloads to caller-owned output. Errors are sticky.
class Demux {
public:
    explicit Demux(uint64_t requested = 0) : request(requested) {}
    bool push(Bytes input, std::vector<uint8_t>& output);
    bool finish();
    const std::string& error() const { return message; }
    const Track& selected() const { return choice; }
    uint64_t timestamp_scale() const { return scale; }

private:
    struct Master {
        uint32_t id;
        uint64_t end; // inherited parent limit for unknown sizes
        bool unknown;
    };
    std::vector<Master> stack;
    std::vector<uint8_t> header, data;
    uint64_t request, pos = 0, left = 0, scale = 1000000;
    uint32_t leaf = 0;
    unsigned max_size = 8;
    Track entry, choice;
    bool document = false, segment = false, doctype = false, group_block = false;
    bool probing = false, done = false;
    std::string message;

    bool fail(const char* why);
    bool begin(uint32_t id, uint64_t size, bool unknown);
    bool close_master();
    bool consume(std::vector<uint8_t>& output);
};
} // namespace matroska
