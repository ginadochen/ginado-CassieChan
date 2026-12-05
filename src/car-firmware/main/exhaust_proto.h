#pragma once

#include <cstddef>
#include <cstdint>

// ============================================================================
// Shared Exhaust Telemetry Protocol (K151 <-> ATOM Lite via ESP-NOW & WebSocket)
// ============================================================================

constexpr uint32_t kExhaustPacketMagic   = 0x58474558U;  // "XGEX"
constexpr uint8_t  kExhaustPacketVersion = 1;

enum class ExhaustProfile : uint8_t {
    FerrariV12   = 0,  // Ferrari 812 GTS 6.5L NA V12 9-band dyno (redline 8900 RPM)
    FerrariV8    = 1,  // Porsche 911 GT3 4.0L NA Flat-6 8-band dyno (redline 9000 RPM)
    MuscleAmgV8  = 2,  // Mercedes-AMG C63 / GT V8 7-band + thunder pops (redline 7000 RPM)
    TurboPopBang = 3,  // VW Golf R (EA888 2.0T Akrapovic 7-band + DSG Pop & Bang, redline 6800 RPM)
    Count        = 4,
};

inline const char* exhaustProfileName(ExhaustProfile p) {
    switch (p) {
        case ExhaustProfile::FerrariV12:   return "Ferrari 812 GTS (9-Band V12)";
        case ExhaustProfile::FerrariV8:    return "Porsche 911 GT3 (8-Band Flat-6)";
        case ExhaustProfile::MuscleAmgV8:  return "Mercedes-AMG C63/GT (7-Band V8)";
        case ExhaustProfile::TurboPopBang: return "VW Golf R (7-Band Akrapovic)";
        default:                           return "Ferrari 812 GTS";
    }
}

enum ExhaustEventBits : uint8_t {
    kExhaustEvtNone     = 0,
    kExhaustEvtIgnition = (1 << 0),  // Cold-start / combat-enter roar
    kExhaustEvtUpshift  = (1 << 1),  // DCT lightning upshift bark
    kExhaustEvtBackfire = (1 << 2),  // Off-throttle Pop & Bang exhaust crackle
    kExhaustEvtTurboBov = (1 << 3),  // Turbo blow-off valve flutter ("pssshhh")
};

#pragma pack(push, 1)
struct ExhaustPacket {
    uint32_t magic;      // kExhaustPacketMagic
    uint8_t  version;    // kExhaustPacketVersion
    uint8_t  active;     // 0 = standby (mute), 1 = combat active
    uint8_t  profile;    // ExhaustProfile (0..3)
    uint8_t  gear;       // 1..6
    uint16_t rpm;        // 750..9000
    uint8_t  throttle;   // 0..100
    uint8_t  events;     // ExhaustEventBits bitmask
    int16_t  long_mg;    // Longitudinal accel in milli-G (+forward accel, -braking)
    int16_t  lat_mg;     // Lateral accel in milli-G
    uint32_t seq;        // Monotonic packet sequence number
    uint16_t crc16;      // CRC-16/CCITT-FALSE over preceding bytes
};
#pragma pack(pop)

static_assert(sizeof(ExhaustPacket) == 22, "ExhaustPacket must stay 22 bytes packed");

inline uint16_t exhaustCrc16(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
        }
    }
    return crc;
}

inline void exhaustFinalizePacket(ExhaustPacket& pkt) {
    pkt.magic   = kExhaustPacketMagic;
    pkt.version = kExhaustPacketVersion;
    pkt.crc16   = exhaustCrc16(reinterpret_cast<const uint8_t*>(&pkt), sizeof(ExhaustPacket) - sizeof(pkt.crc16));
}

inline bool exhaustValidatePacket(const ExhaustPacket& pkt) {
    if (pkt.magic != kExhaustPacketMagic || pkt.version != kExhaustPacketVersion) {
        return false;
    }
    uint16_t expected =
        exhaustCrc16(reinterpret_cast<const uint8_t*>(&pkt), sizeof(ExhaustPacket) - sizeof(pkt.crc16));
    return pkt.crc16 == expected;
}

// ============================================================================
// Wireless Voice Audio Bridge Protocol (K151 <-> ATOM Lite via ESP-NOW)
//   - VoiceAudioPacket ("XGVA"): K151 -> ATOM Lite, self-contained IMA-ADPCM blocks
//   - BtNodeStatusPacket ("XGBT"): ATOM Lite -> K151, BT state & steering-wheel AVRCP abort
// ============================================================================

constexpr uint32_t kVoicePacketMagic     = 0x58475641U;  // "XGVA"
constexpr uint8_t  kVoicePacketVersion   = 1;
constexpr size_t   kVoiceMaxAdpcmBytes   = 224;          // 224 bytes -> up to 448 nibbles -> 449 samples
constexpr size_t   kVoiceBlockSamples    = 448;          // 1 pred + 447 nibbles (224 B payload, 18.67 ms @ 24kHz)

enum VoicePacketFlags : uint8_t {
    kVoiceFlagNone  = 0,
    kVoiceFlagStart = (1 << 0),  // Start of new speech stream (flush/reset player)
    kVoiceFlagEnd   = (1 << 1),  // Graceful end-of-stream (drain remaining buffer)
    kVoiceFlagAbort = (1 << 2),  // Immediate abort (silence & flush immediately)
};

#pragma pack(push, 1)
struct VoiceAudioPacket {
    uint32_t magic;                      // kVoicePacketMagic ("XGVA")
    uint8_t  version;                    // kVoicePacketVersion
    uint8_t  flags;                      // VoicePacketFlags bitmask
    uint8_t  stream_id;                  // Monotonic stream session ID
    uint8_t  step_index;                 // Initial IMA-ADPCM step index (0..88)
    uint16_t sample_rate;                // Source PCM sample rate in Hz (e.g. 24000 or 16000)
    uint16_t seq;                        // Packet sequence within stream
    int16_t  pred_sample;                // First PCM sample (IMA-ADPCM initial predictor)
    uint16_t sample_count;               // Total mono PCM samples represented (0 for control-only pkt)
    uint8_t  adpcm[kVoiceMaxAdpcmBytes]; // 4-bit IMA-ADPCM nibbles for samples [1..sample_count-1]
};
#pragma pack(pop)

constexpr size_t kVoiceHeaderBytes = sizeof(VoiceAudioPacket) - kVoiceMaxAdpcmBytes;
static_assert(kVoiceHeaderBytes == 16, "VoiceAudioPacket header must be 16 bytes");
static_assert(sizeof(VoiceAudioPacket) == 240, "VoiceAudioPacket must fit inside 250-byte ESP-NOW v1 frame");

inline size_t voiceAdpcmBytesForSamples(uint16_t sample_count) {
    return (sample_count <= 1) ? 0 : static_cast<size_t>(sample_count / 2);
}

inline size_t voicePacketWireSize(uint16_t sample_count) {
    return kVoiceHeaderBytes + voiceAdpcmBytesForSamples(sample_count);
}

constexpr uint32_t kBtStatusMagic   = 0x58474254U;  // "XGBT"
constexpr uint8_t  kBtStatusVersion = 1;

enum BtNodeEventBits : uint8_t {
    kBtEvtNone       = 0,
    kBtEvtAbortVoice = (1 << 0),  // Car AVRCP Pause/Stop pressed -> abort K151 speech playback
};

#pragma pack(push, 1)
struct BtNodeStatusPacket {
    uint32_t magic;          // kBtStatusMagic ("XGBT")
    uint8_t  version;        // kBtStatusVersion
    uint8_t  bt_state;       // BtAudioState (0=Disconn, 1=Scan, 2=Connecting, 3=Connected, 4=Streaming)
    uint8_t  hfp_connected;  // 0/1
    uint8_t  voice_active;   // 0/1 (ATOM Lite currently outputting K151 voice)
    uint8_t  events;         // BtNodeEventBits
    uint8_t  reserved;
    uint16_t buf_ms;         // Buffered voice audio on ATOM Lite (ms)
    uint16_t rx_voice_pkts;  // Rolling voice packet counter
    uint16_t crc16;          // CRC-16/CCITT-FALSE
};
#pragma pack(pop)

static_assert(sizeof(BtNodeStatusPacket) == 16, "BtNodeStatusPacket must be 16 bytes");

inline void btStatusFinalizePacket(BtNodeStatusPacket& pkt) {
    pkt.magic   = kBtStatusMagic;
    pkt.version = kBtStatusVersion;
    pkt.crc16   = exhaustCrc16(reinterpret_cast<const uint8_t*>(&pkt), sizeof(BtNodeStatusPacket) - sizeof(pkt.crc16));
}

inline bool btStatusValidatePacket(const BtNodeStatusPacket& pkt) {
    if (pkt.magic != kBtStatusMagic || pkt.version != kBtStatusVersion) {
        return false;
    }
    uint16_t expected =
        exhaustCrc16(reinterpret_cast<const uint8_t*>(&pkt), sizeof(BtNodeStatusPacket) - sizeof(pkt.crc16));
    return pkt.crc16 == expected;
}

// ============================================================================
// Header-only Standard Intel/DVI IMA-ADPCM Codec (zero heap, self-contained blocks)
// ============================================================================

inline constexpr int8_t kImaIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
};

inline constexpr int16_t kImaStepTable[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

inline uint8_t imaAdpcmEncodeNibble(int16_t sample, int32_t& pred, int& idx) {
    int32_t step   = kImaStepTable[idx];
    int32_t diff   = static_cast<int32_t>(sample) - pred;
    uint8_t code   = 0;
    if (diff < 0) {
        code = 8;
        diff = -diff;
    }
    int32_t vpdiff = step >> 3;
    if (diff >= step) {
        code |= 4;
        diff -= step;
        vpdiff += step;
    }
    step >>= 1;
    if (diff >= step) {
        code |= 2;
        diff -= step;
        vpdiff += step;
    }
    step >>= 1;
    if (diff >= step) {
        code |= 1;
        vpdiff += step;
    }
    if (code & 8) pred -= vpdiff;
    else pred += vpdiff;
    if (pred > 32767) pred = 32767;
    else if (pred < -32768) pred = -32768;

    idx += kImaIndexTable[code];
    if (idx < 0) idx = 0;
    else if (idx > 88) idx = 88;
    return code;
}

inline int16_t imaAdpcmDecodeNibble(uint8_t code, int32_t& pred, int& idx) {
    code &= 0x0F;
    int32_t step   = kImaStepTable[idx];
    int32_t vpdiff = step >> 3;
    if (code & 4) vpdiff += step;
    if (code & 2) vpdiff += (step >> 1);
    if (code & 1) vpdiff += (step >> 2);
    if (code & 8) pred -= vpdiff;
    else pred += vpdiff;
    if (pred > 32767) pred = 32767;
    else if (pred < -32768) pred = -32768;

    idx += kImaIndexTable[code];
    if (idx < 0) idx = 0;
    else if (idx > 88) idx = 88;
    return static_cast<int16_t>(pred);
}

inline void imaAdpcmEncodeBlock(const int16_t* pcm, uint16_t count, VoiceAudioPacket& pkt, int& state_idx) {
    if (state_idx < 0) state_idx = 0;
    else if (state_idx > 88) state_idx = 88;
    if (!pcm || count == 0) {
        pkt.pred_sample  = 0;
        pkt.step_index   = static_cast<uint8_t>(state_idx);
        pkt.sample_count = 0;
        return;
    }
    if (count > kVoiceBlockSamples) count = kVoiceBlockSamples;
    int32_t pred     = pcm[0];
    int     idx      = state_idx;
    pkt.pred_sample  = pcm[0];
    pkt.step_index   = static_cast<uint8_t>(idx);
    pkt.sample_count = count;

    size_t out_bytes = voiceAdpcmBytesForSamples(count);
    for (size_t b = 0; b < out_bytes; ++b) pkt.adpcm[b] = 0;

    for (uint16_t i = 1; i < count; ++i) {
        uint8_t nib = imaAdpcmEncodeNibble(pcm[i], pred, idx);
        size_t  pos = static_cast<size_t>(i - 1);
        if ((pos & 1) == 0) pkt.adpcm[pos >> 1] = nib;
        else pkt.adpcm[pos >> 1] |= static_cast<uint8_t>(nib << 4);
    }
    state_idx = idx;
}

inline uint16_t imaAdpcmDecodeBlock(const VoiceAudioPacket& pkt, int16_t* out_pcm, uint16_t max_samples) {
    if (!out_pcm || pkt.sample_count == 0 || max_samples == 0) return 0;
    uint16_t n = pkt.sample_count;
    if (n > kVoiceBlockSamples) n = kVoiceBlockSamples;
    if (n > max_samples) n = max_samples;

    int32_t pred = pkt.pred_sample;
    int     idx  = pkt.step_index;
    if (idx < 0) idx = 0;
    else if (idx > 88) idx = 88;

    out_pcm[0] = pkt.pred_sample;
    for (uint16_t i = 1; i < n; ++i) {
        size_t  pos = static_cast<size_t>(i - 1);
        uint8_t b   = pkt.adpcm[pos >> 1];
        uint8_t nib = (pos & 1) ? static_cast<uint8_t>(b >> 4) : static_cast<uint8_t>(b & 0x0F);
        out_pcm[i]  = imaAdpcmDecodeNibble(nib, pred, idx);
    }
    return n;
}
