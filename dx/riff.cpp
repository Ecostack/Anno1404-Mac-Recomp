// riff.cpp - RIFF WAVE in guest memory: the header a game hands a sound
// library after reading a .wav itself. PCM (format tag 1) only, except for
// riff_decode_wave, which also expands IMA ADPCM.
#include "riff.h"
#include "../runtime/memory.h"

#include <algorithm>
#include <cstring>

// Walk padded chunks without trusting their lengths to fit the guest image.
// A truncated data chunk exposes only its available bytes, never adjacent memory.
bool riff_parse_wave(uint32_t p, uint32_t bytes, RiffWave *out) {
    if (!out || bytes < 12 || !gm_valid(p, bytes) || rd32(p) != 0x46464952 /* RIFF */ ||
        rd32(p + 8) != 0x45564157 /* WAVE */)
        return false;
    uint32_t at = p + 12, end = p + bytes;
    bool have_fmt = false;
    RiffWave wave{};
    while (end - at >= 8) {
        uint32_t id = rd32(at), size = rd32(at + 4);
        uint32_t data = at + 8, available = end - data;
        if (id == 0x20746d66 /* fmt  */) {
            if (size < 16 || size > available || rd16(data) != 1)
                return false;
            wave.channels = rd16(data + 2);
            wave.rate = rd32(data + 4);
            wave.bits = rd16(data + 14);
            if ((wave.channels != 1 && wave.channels != 2) || !wave.rate || wave.rate > INT32_MAX ||
                (wave.bits != 8 && wave.bits != 16))
                return false;
            have_fmt = true;
        } else if (id == 0x61746164 /* data */ && have_fmt) {
            wave.pcm = data;
            wave.pcm_bytes = size > available ? available : size;
            if (!wave.pcm_bytes)
                return false;
            *out = wave;
            return true;
        }
        uint64_t padded = (uint64_t)size + (size & 1u);
        if (padded > available)
            return false;
        at = data + (uint32_t)padded;
    }
    return false;
}

namespace {

uint16_t host_u16(const uint8_t *p) {
    return (uint16_t)(p[0] | p[1] << 8);
}
uint32_t host_u32(const uint8_t *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

struct ImaState {
    int32_t predictor = 0, index = 0;
};

int16_t ima_next(ImaState &s, uint8_t nibble) {
    static const int16_t STEPS[89] = {
        7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,   21,    23,
        25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,   73,    80,
        88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,  253,   279,
        307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,  876,   963,
        1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749, 3024,  3327,
        3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493, 10442, 11487,
        12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
    static const int8_t INDEX_STEP[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
    int32_t step = STEPS[s.index];
    int32_t delta = step >> 3;
    if (nibble & 1)
        delta += step >> 2;
    if (nibble & 2)
        delta += step >> 1;
    if (nibble & 4)
        delta += step;
    s.predictor = std::clamp(s.predictor + (nibble & 8 ? -delta : delta), -32768, 32767);
    s.index = std::clamp(s.index + INDEX_STEP[nibble & 7], 0, 88);
    return (int16_t)s.predictor;
}

// Each block opens with a predictor and step index per channel, then holds
// nibbles low first, grouped in four bytes per channel when stereo.
bool ima_decode(const uint8_t *data, uint32_t size, uint32_t block, uint32_t channels,
                std::vector<int16_t> &pcm) {
    uint32_t header = 4 * channels;
    if (block <= header || (block - header) % (4 * channels))
        return false;
    for (uint32_t at = 0; size - at > header; at += block) {
        const uint8_t *p = data + at;
        uint32_t bytes = std::min(block, size - at) - header;
        ImaState state[2];
        for (uint32_t ch = 0; ch < channels; ++ch) {
            state[ch].predictor = (int16_t)host_u16(p + 4 * ch);
            state[ch].index = std::min<int32_t>(p[4 * ch + 2], 88);
            pcm.push_back((int16_t)state[ch].predictor);
        }
        p += header;
        std::vector<int16_t> left, right;
        for (uint32_t group = 0; (group + 1) * 4 * channels <= bytes; ++group)
            for (uint32_t ch = 0; ch < channels; ++ch)
                for (uint32_t i = 0; i < 4; ++i) {
                    uint8_t byte = p[group * 4 * channels + ch * 4 + i];
                    auto &out = ch ? right : left;
                    out.push_back(ima_next(state[ch], byte & 15));
                    out.push_back(ima_next(state[ch], byte >> 4));
                }
        for (size_t i = 0; i < left.size(); ++i) {
            pcm.push_back(left[i]);
            if (channels == 2)
                pcm.push_back(right[i]);
        }
        if (block > size - at)
            break;
    }
    return !pcm.empty();
}

} // namespace

bool riff_decode_wave(const uint8_t *bytes, uint32_t size, RiffDecoded *out) {
    if (!out || size < 12 || memcmp(bytes, "RIFF", 4) || memcmp(bytes + 8, "WAVE", 4))
        return false;
    uint32_t at = 12, tag = 0, block = 0, bits = 0;
    RiffDecoded wave;
    while (size - at >= 8) {
        uint32_t chunk = host_u32(bytes + at), length = host_u32(bytes + at + 4);
        const uint8_t *data = bytes + at + 8;
        uint32_t available = size - at - 8;
        if (chunk == 0x20746d66 /* fmt  */) {
            if (length < 16 || length > available)
                return false;
            tag = host_u16(data);
            wave.channels = host_u16(data + 2);
            wave.rate = host_u32(data + 4);
            block = host_u16(data + 12);
            bits = host_u16(data + 14);
            if ((wave.channels != 1 && wave.channels != 2) || !wave.rate || wave.rate > INT32_MAX)
                return false;
        } else if (chunk == 0x61746164 /* data */ && tag) {
            uint32_t used = std::min(length, available);
            if (tag == 0x11 && bits == 4) {
                if (!ima_decode(data, used, block, wave.channels, wave.pcm))
                    return false;
            } else if (tag == 1 && bits == 16) {
                wave.pcm.resize(used / 2);
                memcpy(wave.pcm.data(), data, used & ~1u);
            } else if (tag == 1 && bits == 8) {
                wave.pcm.resize(used);
                for (uint32_t i = 0; i < used; ++i)
                    wave.pcm[i] = (int16_t)((data[i] - 128) * 256);
            } else {
                return false;
            }
            *out = std::move(wave);
            return !out->pcm.empty();
        }
        uint64_t padded = (uint64_t)length + (length & 1u);
        if (padded > available)
            return false;
        at += 8 + (uint32_t)padded;
    }
    return false;
}
