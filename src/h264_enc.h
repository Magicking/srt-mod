#ifndef __SRT_MOD_H264_ENC_H__
#define __SRT_MOD_H264_ENC_H__

// Minimal, dependency-free H.264 (Constrained Baseline) encoder tuned for
// the norns screen: low resolution, few gray levels, mostly static content.
//
// Every frame is either:
//   - an IDR picture where every macroblock is I_PCM (raw, lossless), or
//   - a P picture where unchanged macroblocks are P_Skip and changed ones
//     are I_PCM.
// Deblocking is disabled, and with only zero motion vectors in play a
// P_Skip macroblock is an exact copy of the reference, so the decoded
// output is bit-exact with the input luma.

#include <cstddef>
#include <cstdint>
#include <vector>

class BitWriter {
public:
    void u(int bits, uint32_t value);
    void ue(uint32_t value);
    void se(int32_t value);
    void trailing_bits();      // rbsp_trailing_bits()
    void align_zero();         // zero bits up to the next byte boundary
    void bytes(const uint8_t* data, size_t n); // must be byte aligned
    bool aligned() const { return nbits == 0; }
    const std::vector<uint8_t>& data() const { return buf; }
    void clear() { buf.clear(); acc = 0; nbits = 0; }
private:
    std::vector<uint8_t> buf;
    uint32_t acc = 0;
    int nbits = 0;
};

class H264Encoder {
public:
    // width/height: visible size of the source luma plane (before scaling).
    // scale: integer nearest-neighbour upscale factor (1..8).
    H264Encoder(int width, int height, int scale);

    int width() const { return src_w; }
    int height() const { return src_h; }
    int out_width() const { return out_w; }
    int out_height() const { return out_h; }

    // Ask for the next frame to be an IDR (with SPS/PPS).
    void force_idr() { idr_pending = true; }

    // Encode one frame of 8-bit luma (stride = width) into an Annex-B access
    // unit appended to `out`. Returns true if the frame is an IDR.
    bool encode(const uint8_t* luma, std::vector<uint8_t>& out);

private:
    void write_sps(std::vector<uint8_t>& out);
    void write_pps(std::vector<uint8_t>& out);
    void write_aud(std::vector<uint8_t>& out, bool idr);
    void write_slice(std::vector<uint8_t>& out, bool idr);
    void put_mb_pcm(BitWriter& bw, int mbx, int mby);
    void scale_into_cur(const uint8_t* luma);

    int src_w, src_h, scale;
    int out_w, out_h;      // scaled visible size (rounded up to even)
    int mbs_w, mbs_h;      // macroblock counts
    int pad_w, pad_h;      // padded (multiple of 16) size

    std::vector<uint8_t> cur;   // padded luma, pad_w * pad_h
    std::vector<uint8_t> ref;   // previous decoded picture (== previous input)
    std::vector<bool> changed;  // per-macroblock change map
    bool idr_pending = true;
    bool have_ref = false;
    unsigned frame_num = 0;
    unsigned idr_pic_id = 0;
    BitWriter bw;
};

// Append NAL unit (start code + header + emulation-prevented RBSP).
void h264_write_nal(std::vector<uint8_t>& out, int nal_ref_idc, int nal_type,
                    const std::vector<uint8_t>& rbsp);

#endif
