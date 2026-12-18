#include "lpcm.h"

#include <cmath>

LpcmPacker::LpcmPacker(int channels, int rate, int bits_)
: in_ch(channels < 1 ? 1 : (channels > 8 ? 8 : channels)),
  bits(bits_ == 24 ? 24 : 16)
{
    out_ch = (in_ch + 1) & ~1; // odd channel counts are stored padded
    switch (rate) {
        case 48000: rate_code = 1; break;
        case 96000: rate_code = 4; break;
        case 192000: rate_code = 5; break;
        default: rate_code = 0; break;
    }
    // channel assignment codes: mono, stereo, 3/0, 2/2, 3/2, 3/2+lfe,
    // 3/4, 3/4+lfe. JACK ports are mapped in order.
    static const uint8_t layout_for[9] = { 0, 1, 3, 4, 7, 8, 9, 10, 11 };
    layout_code = layout_for[in_ch];
}

static inline int32_t to_int(float f, int bits) {
    if (!(f == f)) f = 0.0f; // NaN
    if (f > 1.0f) f = 1.0f;
    if (f < -1.0f) f = -1.0f;
    const int32_t max = (1 << (bits - 1)) - 1;
    return (int32_t)lrintf(f * (float)max);
}

void LpcmPacker::pack(const float* in, size_t frames, std::vector<uint8_t>& out) {
    const size_t bytes_per_sample = bits == 24 ? 3 : 2;
    const size_t payload = frames * out_ch * bytes_per_sample;

    out.clear();
    out.reserve(4 + payload);
    // header: audio_data_payload_size(16) channel_assignment(4)
    // sampling_frequency(4) bits_per_sample(2) start_flag(1) reserved(5)
    out.push_back((uint8_t)(payload >> 8));
    out.push_back((uint8_t)payload);
    out.push_back((uint8_t)((layout_code << 4) | rate_code));
    out.push_back((uint8_t)((bits == 24 ? 3 : 1) << 6));

    for (size_t f = 0; f < frames; f++) {
        const float* s = in + f * in_ch;
        for (int ch = 0; ch < out_ch; ch++) {
            int32_t v = to_int(ch < in_ch ? s[ch] : 0.0f, bits);
            if (bits == 24) out.push_back((uint8_t)(v >> 16));
            out.push_back((uint8_t)(v >> 8));
            out.push_back((uint8_t)v);
        }
    }
}
