// Offline check of the H.264 / LPCM / TS path:
//   encode_file out.ts src_luma.raw src_audio.s16 [scale] [bits]
// Writes NFRAMES synthetic 128x64 frames (16 gray levels, moving shapes,
// static areas) plus a sine tone, and dumps the exact source luma
// (upscaled) and audio so the decoder output can be compared byte-wise.
#include "h264_enc.h"
#include "lpcm.h"
#include "ts_mux.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

static const int W = 128, H = 64, NFRAMES = 180, FPS = 60, RATE = 48000;

static void draw(std::vector<uint8_t>& px, int t) {
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int level = 0;
            if (y < 10) level = (x / 8) & 15;                         // static ramp
            int cx = (t * 2) % W, cy = 32 + (int)(20 * sin(t * 0.1));
            if ((x - cx) * (x - cx) + (y - cy) * (y - cy) < 64) level = 15;
            if (t % 60 < 30 && x > 100 && y > 50) level = 7;            // blinking box
            px[y * W + x] = (uint8_t)(level * 17);
        }
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s out.ts src_luma.raw src_audio.pcm [scale] [bits]\n", argv[0]);
        return 2;
    }
    int scale = argc > 4 ? atoi(argv[4]) : 1;
    int bits = argc > 5 ? atoi(argv[5]) : 16;
    FILE* ts = fopen(argv[1], "wb");
    FILE* raw = fopen(argv[2], "wb");
    FILE* pcm = fopen(argv[3], "wb");
    if (!ts || !raw || !pcm) { perror("fopen"); return 1; }

    H264Encoder enc(W, H, scale);
    LpcmPacker packer(2, RATE, bits);
    TsMuxer mux(true);
    std::vector<uint8_t> px(W * H), au, out, frame;
    std::vector<float> audio;
    const int spf = RATE / FPS; // 800 samples per video frame
    size_t total_ts = 0;
    long sample = 0;

    for (int t = 0; t < NFRAMES; t++) {
        draw(px, t);
        uint64_t pts = 90000 + (uint64_t)t * 90000 / FPS;
        out.clear();
        if (t % 60 == 0) { mux.write_tables(out); enc.force_idr(); }
        au.clear();
        bool idr = enc.encode(px.data(), au);
        mux.write_video(out, au, pts, (pts - 9000) * 300, idr);

        audio.resize(spf * 2);
        uint64_t apts = 90000 + (uint64_t)sample * 90000 / RATE;
        for (int i = 0; i < spf; i++, sample++) {
            float v = 0.5f * sinf(2 * (float)M_PI * 1000.0f * sample / RATE);
            audio[i * 2] = v;
            audio[i * 2 + 1] = -v;
            if (bits == 16) {
                int16_t s[2] = { (int16_t)lrintf(v * 32767), (int16_t)lrintf(-v * 32767) };
                fwrite(s, 2, 2, pcm);
            } else {
                int32_t s[2] = { (int32_t)lrintf(v * 8388607) * 256, (int32_t)lrintf(-v * 8388607) * 256 };
                fwrite(s, 4, 2, pcm);
            }
        }
        packer.pack(audio.data(), spf, frame);
        mux.write_audio(out, frame, apts);
        fwrite(out.data(), 1, out.size(), ts);
        total_ts += out.size();

        // reference output: upscaled luma, cropped to the visible size
        for (int y = 0; y < enc.out_height(); y++)
            for (int x = 0; x < enc.out_width(); x++) {
                int sx = x / scale < W ? x / scale : W - 1;
                int sy = y / scale < H ? y / scale : H - 1;
                fputc(px[sy * W + sx], raw);
            }
        if (t < 3 || t == 60) fprintf(stderr, "frame %d: %zu bytes%s\n", t, au.size(), idr ? " (IDR)" : "");
    }
    fprintf(stderr, "%d frames, %zu TS bytes, avg %.1f kbit/s\n", NFRAMES, total_ts,
            total_ts * 8.0 / (NFRAMES / (double)FPS) / 1000);
    fclose(ts); fclose(raw); fclose(pcm);
    return 0;
}
