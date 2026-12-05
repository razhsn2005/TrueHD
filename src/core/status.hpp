// status.hpp - error codes for the bitstream layers. The decoding path never
// throws; every fallible function returns Status.
#pragma once

#include <cstdint>

namespace thd {

enum class Status : int {
    Ok = 0,
    NeedMoreData,       // streaming: not enough bytes buffered yet
    EndOfStream,        // no further access units
    Truncated,          // structure extends past the available data
    BadCheckNibble,     // S1 4.1.1
    BadAccessUnitLength,// S1 4.1.2: too short for its own header/directory, or zero
    BadFormatSync,      // S1 4.2.1
    BadSignature,       // S1 4.2.3
    BadMajorSyncCrc,    // S1 4.2.10
    NoMajorSync,        // a minor-sync access unit before any major sync
    BadSubstreamCount,  // substreams == 0
    BadDirectory,       // end pointers non-monotonic or outside the access unit
    BadSubstreamParity, // S1 4.6.6
    BadSubstreamCrc,    // S1 4.6.7
    BadExtraData,       // S1 4.8 length nibble / length / parity
    Unsupported,        // valid but outside scope (e.g. FBB syntax)
    InvalidArgument,
};

const char* to_string(Status s) noexcept;

} // namespace thd
