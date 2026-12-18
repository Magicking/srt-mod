#ifndef __SRT_MOD_LPCM_H__
#define __SRT_MOD_LPCM_H__

// Blu-ray style LPCM ("HDMV" LPCM, MPEG-TS stream_type 0x80) frame packer:
// uncompressed PCM with a 4-byte header, big-endian samples. Chosen over
// SMPTE 302M because ffmpeg-based receivers (OBS, ffplay, TouchDesigner)
// identify it from the PMT alone, while 302M triggers seconds of content
// probing before playback starts.
// 48/96/192 kHz; 1..8 channels (odd counts padded); 16 or 24 bits.

#include <cstddef>
#include <cstdint>
#include <vector>

class LpcmPacker {
public:
    LpcmPacker(int channels, int rate, int bits);

    bool ok() const { return rate_code != 0; }
    int channels() const { return in_ch; }

    // Pack `frames` frames of interleaved float samples (in_ch per frame,
    // range -1..1) into one LPCM frame (header + payload), replacing `out`.
    void pack(const float* interleaved, size_t frames, std::vector<uint8_t>& out);

private:
    int in_ch, out_ch, bits;
    uint8_t rate_code, layout_code;
};

#endif
