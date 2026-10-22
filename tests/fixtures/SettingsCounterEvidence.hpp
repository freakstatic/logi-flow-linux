#pragma once

#include <array>
#include <cstdint>

namespace settings_evidence {

// Settings payloads only: no captured session keys. Source summaries and outer
// plaintext files are checked separately by the opt-in external evidence test.
// These observations do not prescribe a universal Linux reply-counter policy.
struct Packet {
    int frame;
    const char* summary;
    const char* plaintext;
    const char* source;
    int sourcePort;
    const char* destination;
    int destinationPort;
    std::uint32_t channel;
    std::uint32_t counter;
    const char* payloadHex;
};

inline constexpr const char* reconciliationSummary =
    "decrypted/flow172_to_27_20260525_1614/summary.json";
inline constexpr std::array<Packet, 4> reconciliation{{
    {14, reconciliationSummary,
     "decrypted/flow172_to_27_20260525_1614/frame_000014_18f3bfec.bin",
     "192.168.7.172", 50322, "192.168.7.27", 59869, 1, 1017,
     "0006b0234c47749300000001000003f915686f72697a6f6e74616c"
     "0100010100000006b35b42c4573600000000ffffffff0101"
     "00000001000000011f4445534b544f502d4248534541503901"
     "00000002ffffffff1d64696e6d3148383532373158424301"},
    {15, reconciliationSummary,
     "decrypted/flow172_to_27_20260525_1614/frame_000015_18f3bfec.bin",
     "192.168.7.27", 59869, "192.168.7.172", 50322, 2, 1017,
     "0006b0234c47749300000002000003f915686f72697a6f6e74616c"
     "0100010100000006b35b42c4573600000000ffffffff0101"
     "00000001ffffffff1f4445534b544f502d4248534541503901"
     "00000002000000021d64696e6d3148383532373158424301"},
    {16, reconciliationSummary,
     "decrypted/flow172_to_27_20260525_1614/frame_000016_18f3bfec.bin",
     "192.168.7.172", 50322, "192.168.7.27", 59869, 1, 1018,
     "0006b0234c47749300000001000003fa15686f72697a6f6e74616c"
     "0100010100000006b35b42c4573600000000ffffffff0101"
     "00000001000000011f4445534b544f502d4248534541503901"
     "00000002000000021d64696e6d3148383532373158424301"},
    {17, reconciliationSummary,
     "decrypted/flow172_to_27_20260525_1614/frame_000017_18f3bfec.bin",
     "192.168.7.27", 59869, "192.168.7.172", 50322, 2, 1018,
     "0006b0234c47749300000002000003fa15686f72697a6f6e74616c"
     "0100010100000006b35b42c4573600000000ffffffff0101"
     "00000001000000011f4445534b544f502d4248534541503901"
     "00000002000000021d64696e6d3148383532373158424301"},
}};

inline constexpr const char* incrementSummary =
    "decrypted/pair_172_20_20260522_111540_retry2_on_172/summary.json";
inline constexpr std::array<Packet, 2> increment{{
    {34, incrementSummary,
     "decrypted/pair_172_20_20260522_111540_retry2_on_172/frame_000034_834e2566.bin",
     "192.168.7.20", 49960, "192.168.7.172", 59869, 0, 15706,
     "0006b0234c4774930000000000003d5a15686f72697a6f6e74616c"
     "010001010000ffffffffffffffff00000000ffffffff"
     "1f4445534b544f502d364a4b43474e3001"
     "00000001ffffffff1f4445534b544f502d4248534541503901"
     "00000002ffffffff0101"},
    {35, incrementSummary,
     "decrypted/pair_172_20_20260522_111540_retry2_on_172/frame_000035_834e2566.bin",
     "192.168.7.172", 59869, "192.168.7.20", 49960, 1, 15707,
     "0006b0234c4774930000000100003d5b15686f72697a6f6e74616c"
     "0100010100000006b35b42c4573600000000ffffffff"
     "1f4445534b544f502d364a4b43474e3001"
     "00000001000000011f4445534b544f502d4248534541503901"
     "00000002ffffffff0101"},
}};

// Historical experimental Linux client -> real Windows server. This is not a
// native-Windows-client baseline, but the Windows response is neither echo nor
// incoming+1; only counter and sender-channel bytes differ between the payloads.
inline constexpr const char* nonAdjacentSummary =
    "decrypted/win172_linux241_pingqueue_20260522_1240_packets/summary.json";
inline constexpr std::array<Packet, 2> nonAdjacent{{
    {35, nonAdjacentSummary,
     "decrypted/win172_linux241_pingqueue_20260522_1240_packets/frame_000035_443b7b4e.bin",
     "192.168.7.241", 54886, "192.168.7.172", 59869, 0, 15518,
     "0006b0234c4774930000000000003c9e15686f72697a6f6e74616c"
     "0100010100000006b35b42c4573600000000ffffffff"
     "156465736b746f702d706301"
     "00000001000000011f4445534b544f502d4248534541503901"
     "00000002ffffffff0101"},
    {36, nonAdjacentSummary,
     "decrypted/win172_linux241_pingqueue_20260522_1240_packets/frame_000036_443b7b4e.bin",
     "192.168.7.172", 59869, "192.168.7.241", 54886, 1, 15715,
     "0006b0234c4774930000000100003d6315686f72697a6f6e74616c"
     "0100010100000006b35b42c4573600000000ffffffff"
     "156465736b746f702d706301"
     "00000001000000011f4445534b544f502d4248534541503901"
     "00000002ffffffff0101"},
}};

}  // namespace settings_evidence
