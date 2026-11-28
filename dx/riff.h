// RIFF WAVE images remain in guest memory; pcm is a guest address.
#pragma once
#include <stdint.h>
#include <vector>

struct RiffWave {
    uint32_t pcm;
    uint32_t pcm_bytes;
    uint32_t rate;
    uint16_t channels;
    uint16_t bits;
};

bool riff_parse_wave(uint32_t guest_ptr, uint32_t bytes, RiffWave *out);

// A whole WAVE file decoded to interleaved signed 16-bit PCM, for PCM and for
// IMA ADPCM (format tag 0x11). Unlike riff_parse_wave it reads host memory.
struct RiffDecoded {
    std::vector<int16_t> pcm;
    uint32_t rate = 0, channels = 0;
};

bool riff_decode_wave(const uint8_t *bytes, uint32_t size, RiffDecoded *out);
