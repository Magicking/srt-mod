#include "h264_enc.h"

#include <algorithm>
#include <cstring>

//
// BitWriter
//

void BitWriter::u(int bits, uint32_t value) {
    for (int i = bits - 1; i >= 0; i--) {
        acc = (acc << 1) | ((value >> i) & 1);
        if (++nbits == 8) {
            buf.push_back((uint8_t)acc);
            acc = 0;
            nbits = 0;
        }
    }
}

void BitWriter::ue(uint32_t value) {
    uint64_t v = (uint64_t)value + 1;
    int len = 0;
    while ((v >> len) > 1) len++;
    u(len, 0);
    // write len+1 bits of v (top bit is the 1 separator)
    for (int i = len; i >= 0; i--) {
        u(1, (uint32_t)((v >> i) & 1));
    }
}

void BitWriter::se(int32_t value) {
    ue(value > 0 ? (uint32_t)(2 * value - 1) : (uint32_t)(-2 * (int64_t)value));
}

void BitWriter::align_zero() {
    while (nbits != 0) u(1, 0);
}

void BitWriter::trailing_bits() {
    u(1, 1);
    align_zero();
}

void BitWriter::bytes(const uint8_t* data, size_t n) {
    buf.insert(buf.end(), data, data + n);
}

//
// NAL framing
//

void h264_write_nal(std::vector<uint8_t>& out, int nal_ref_idc, int nal_type,
                    const std::vector<uint8_t>& rbsp) {
    static const uint8_t start[4] = {0, 0, 0, 1};
    out.insert(out.end(), start, start + 4);
    out.push_back((uint8_t)(((nal_ref_idc & 3) << 5) | (nal_type & 31)));
    int zeros = 0;
    for (uint8_t b : rbsp) {
        if (zeros >= 2 && b <= 3) {
            out.push_back(3); // emulation_prevention_three_byte
            zeros = 0;
        }
        out.push_back(b);
        zeros = (b == 0) ? zeros + 1 : 0;
    }
    // an RBSP ending in 0x00 would need cabac_zero_words handling; our
    // RBSPs always end with the stop bit, so the last byte is never zero.
}

//
// H264Encoder
//

enum {
    NAL_SLICE = 1,
    NAL_IDR = 5,
    NAL_SPS = 7,
    NAL_PPS = 8,
    NAL_AUD = 9,
};

H264Encoder::H264Encoder(int width, int height, int scale_)
: src_w(width), src_h(height), scale(std::max(1, std::min(8, scale_)))
{
    out_w = src_w * scale;
    out_h = src_h * scale;
    // 4:2:0 cropping works in units of 2 pixels: round the visible size up
    out_w += out_w & 1;
    out_h += out_h & 1;
    mbs_w = (out_w + 15) / 16;
    mbs_h = (out_h + 15) / 16;
    pad_w = mbs_w * 16;
    pad_h = mbs_h * 16;
    cur.assign((size_t)pad_w * pad_h, 0);
    ref.assign((size_t)pad_w * pad_h, 0);
    changed.assign((size_t)mbs_w * mbs_h, true);
}

void H264Encoder::write_sps(std::vector<uint8_t>& out) {
    bw.clear();
    bw.u(8, 66);        // profile_idc: Baseline
    bw.u(1, 1);         // constraint_set0_flag
    bw.u(1, 1);         // constraint_set1_flag (=> Constrained Baseline)
    bw.u(1, 0);         // constraint_set2_flag
    bw.u(1, 0);         // constraint_set3_flag
    bw.u(4, 0);         // constraint_set4/5_flag + reserved_zero_2bits
    // level: 3.1 covers up to 3600 MBs/frame, plenty for scaled screens;
    // larger images get 4.0 (8192 MBs) / 5.1 for anything bigger.
    int mbs = mbs_w * mbs_h;
    bw.u(8, mbs <= 3600 ? 31 : (mbs <= 8192 ? 40 : 51));
    bw.ue(0);           // seq_parameter_set_id
    bw.ue(0);           // log2_max_frame_num_minus4 -> 4-bit frame_num
    bw.ue(2);           // pic_order_cnt_type: output order == decode order
    bw.ue(1);           // max_num_ref_frames
    bw.u(1, 0);         // gaps_in_frame_num_value_allowed_flag
    bw.ue(mbs_w - 1);   // pic_width_in_mbs_minus1
    bw.ue(mbs_h - 1);   // pic_height_in_map_units_minus1
    bw.u(1, 1);         // frame_mbs_only_flag
    bw.u(1, 1);         // direct_8x8_inference_flag
    bool crop = (pad_w != out_w) || (pad_h != out_h);
    bw.u(1, crop);      // frame_cropping_flag
    if (crop) {
        bw.ue(0);                       // left
        bw.ue((pad_w - out_w) / 2);     // right (CropUnitX = 2)
        bw.ue(0);                       // top
        bw.ue((pad_h - out_h) / 2);     // bottom (CropUnitY = 2)
    }
    bw.u(1, 1);         // vui_parameters_present_flag
    // VUI
    bw.u(1, 0);         // aspect_ratio_info_present_flag
    bw.u(1, 0);         // overscan_info_present_flag
    bw.u(1, 1);         // video_signal_type_present_flag
    bw.u(3, 5);         //   video_format: unspecified
    bw.u(1, 1);         //   video_full_range_flag: luma 0..255
    bw.u(1, 0);         //   colour_description_present_flag
    bw.u(1, 0);         // chroma_loc_info_present_flag
    // no timing info: frames arrive whenever norns flips the screen, so
    // the stream is variable frame rate and the TS timestamps are the truth
    bw.u(1, 0);         // timing_info_present_flag
    bw.u(1, 0);         // nal_hrd_parameters_present_flag
    bw.u(1, 0);         // vcl_hrd_parameters_present_flag
    bw.u(1, 0);         // pic_struct_present_flag
    bw.u(1, 1);         // bitstream_restriction_flag
    bw.u(1, 1);         //   motion_vectors_over_pic_boundaries_flag
    bw.ue(0);           //   max_bytes_per_pic_denom
    bw.ue(0);           //   max_bits_per_mb_denom
    bw.ue(16);          //   log2_max_mv_length_horizontal
    bw.ue(16);          //   log2_max_mv_length_vertical
    bw.ue(0);           //   max_num_reorder_frames: no reordering
    bw.ue(1);           //   max_dec_frame_buffering: output immediately
    bw.trailing_bits();
    h264_write_nal(out, 3, NAL_SPS, bw.data());
}

void H264Encoder::write_pps(std::vector<uint8_t>& out) {
    bw.clear();
    bw.ue(0);           // pic_parameter_set_id
    bw.ue(0);           // seq_parameter_set_id
    bw.u(1, 0);         // entropy_coding_mode_flag: CAVLC
    bw.u(1, 0);         // bottom_field_pic_order_in_frame_present_flag
    bw.ue(0);           // num_slice_groups_minus1
    bw.ue(0);           // num_ref_idx_l0_default_active_minus1
    bw.ue(0);           // num_ref_idx_l1_default_active_minus1
    bw.u(1, 0);         // weighted_pred_flag
    bw.u(2, 0);         // weighted_bipred_idc
    bw.se(0);           // pic_init_qp_minus26
    bw.se(0);           // pic_init_qs_minus26
    bw.se(0);           // chroma_qp_index_offset
    bw.u(1, 1);         // deblocking_filter_control_present_flag
    bw.u(1, 0);         // constrained_intra_pred_flag
    bw.u(1, 0);         // redundant_pic_cnt_present_flag
    bw.trailing_bits();
    h264_write_nal(out, 3, NAL_PPS, bw.data());
}

void H264Encoder::write_aud(std::vector<uint8_t>& out, bool idr) {
    bw.clear();
    bw.u(3, idr ? 0 : 1); // primary_pic_type: I, or I+P
    bw.trailing_bits();
    h264_write_nal(out, 0, NAL_AUD, bw.data());
}

void H264Encoder::put_mb_pcm(BitWriter& w, int mbx, int mby) {
    w.align_zero(); // pcm_alignment_zero_bit
    const uint8_t* src = cur.data() + (size_t)(mby * 16) * pad_w + mbx * 16;
    for (int y = 0; y < 16; y++) {
        w.bytes(src + (size_t)y * pad_w, 16);
    }
    static uint8_t gray_chroma[128];
    static bool init = false;
    if (!init) {
        memset(gray_chroma, 128, sizeof gray_chroma);
        init = true;
    }
    w.bytes(gray_chroma, 128); // Cb 8x8 + Cr 8x8
}

void H264Encoder::write_slice(std::vector<uint8_t>& out, bool idr) {
    bw.clear();
    bw.ue(0);                   // first_mb_in_slice
    bw.ue(idr ? 7 : 5);         // slice_type: I (all) / P (all)
    bw.ue(0);                   // pic_parameter_set_id
    bw.u(4, frame_num & 15);    // frame_num
    if (idr) {
        bw.ue(idr_pic_id & 0xffff);
    }
    // pic_order_cnt_type == 2: nothing
    if (!idr) {
        bw.u(1, 0);             // num_ref_idx_active_override_flag
        bw.u(1, 0);             // ref_pic_list_modification_flag_l0
    }
    // dec_ref_pic_marking()
    if (idr) {
        bw.u(1, 0);             // no_output_of_prior_pics_flag
        bw.u(1, 0);             // long_term_reference_flag
    } else {
        bw.u(1, 0);             // adaptive_ref_pic_marking_mode_flag
    }
    bw.se(0);                   // slice_qp_delta
    bw.ue(1);                   // disable_deblocking_filter_idc: off

    // slice_data()
    const int total = mbs_w * mbs_h;
    if (idr) {
        for (int i = 0; i < total; i++) {
            bw.ue(25);          // mb_type I_PCM (I slice)
            put_mb_pcm(bw, i % mbs_w, i / mbs_w);
        }
    } else {
        int skip_run = 0;
        for (int i = 0; i < total; i++) {
            if (!changed[i]) {
                skip_run++;
                continue;
            }
            bw.ue(skip_run);    // mb_skip_run
            skip_run = 0;
            bw.ue(5 + 25);      // mb_type I_PCM (P slice, intra offset 5)
            put_mb_pcm(bw, i % mbs_w, i / mbs_w);
        }
        if (skip_run > 0) {
            bw.ue(skip_run);
        }
    }
    bw.trailing_bits();         // rbsp_slice_trailing_bits

    h264_write_nal(out, idr ? 3 : 2, idr ? NAL_IDR : NAL_SLICE, bw.data());
}

void H264Encoder::scale_into_cur(const uint8_t* luma) {
    // nearest-neighbour upscale; pixels beyond the source (padding) repeat
    // the last row/column, which is invisible after cropping
    std::vector<int> xmap(pad_w);
    for (int x = 0; x < pad_w; x++) {
        xmap[x] = std::min(x / scale, src_w - 1);
    }
    for (int y = 0; y < pad_h; y++) {
        int sy = std::min(y / scale, src_h - 1);
        const uint8_t* srow = luma + (size_t)sy * src_w;
        uint8_t* drow = cur.data() + (size_t)y * pad_w;
        if (scale == 1) {
            memcpy(drow, srow, src_w);
            if (pad_w > src_w) {
                memset(drow + src_w, srow[src_w - 1], pad_w - src_w);
            }
        } else {
            for (int x = 0; x < pad_w; x++) {
                drow[x] = srow[xmap[x]];
            }
        }
    }
}

bool H264Encoder::encode(const uint8_t* luma, std::vector<uint8_t>& out) {
    scale_into_cur(luma);

    bool idr = idr_pending || !have_ref;
    if (!idr) {
        for (int my = 0; my < mbs_h; my++) {
            for (int mx = 0; mx < mbs_w; mx++) {
                bool diff = false;
                for (int y = 0; y < 16 && !diff; y++) {
                    size_t off = (size_t)(my * 16 + y) * pad_w + mx * 16;
                    diff = memcmp(cur.data() + off, ref.data() + off, 16) != 0;
                }
                changed[my * mbs_w + mx] = diff;
            }
        }
    }

    write_aud(out, idr);
    if (idr) {
        write_sps(out);
        write_pps(out);
        frame_num = 0;
    }
    write_slice(out, idr);

    if (idr) {
        idr_pic_id++;
        idr_pending = false;
    }
    frame_num = (frame_num + 1) & 15;
    ref.swap(cur);
    have_ref = true;
    return idr;
}
