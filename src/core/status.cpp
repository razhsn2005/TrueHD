#include "status.hpp"

namespace thd {

const char* to_string(Status s) noexcept {
    switch (s) {
    case Status::Ok: return "ok";
    case Status::NeedMoreData: return "need more data";
    case Status::EndOfStream: return "end of stream";
    case Status::Truncated: return "truncated";
    case Status::BadCheckNibble: return "check_nibble mismatch";
    case Status::BadAccessUnitLength: return "invalid access_unit_length";
    case Status::BadFormatSync: return "invalid format_sync";
    case Status::BadSignature: return "invalid major sync signature";
    case Status::BadMajorSyncCrc: return "major_sync_info_CRC mismatch";
    case Status::NoMajorSync: return "no major sync seen yet";
    case Status::BadSubstreamCount: return "invalid substream count";
    case Status::BadDirectory: return "invalid substream directory";
    case Status::BadSubstreamParity: return "substream_parity mismatch";
    case Status::BadSubstreamCrc: return "substream_CRC mismatch";
    case Status::BadExtraData: return "invalid EXTRA_DATA";
    case Status::Unsupported: return "unsupported";
    case Status::InvalidArgument: return "invalid argument";
    }
    return "unknown";
}

} // namespace thd
