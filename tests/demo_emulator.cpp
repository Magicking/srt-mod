// Emulated norns screen for demos and recordings: draws a 128x64, 16-level
// sequencer UI with cairo at 60 fps plus a matching pluck synth, and feeds
// both through the real StreamSender (same path as srt_mod.so on norns).
//   demo_emulator <seconds> <out-prefix> <port> [caller-host [streamid]]
// Writes <prefix>.gray (raw 128x64 frames) and <prefix>.wav (the audio).
#include "stream_sender.h"

#include <cairo.h>
#include <srt/srt.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

static const int W = 128, H = 64, RATE = 48000;
static const double STEP = 0.125;                 // 16th notes at 120 bpm
static const int PATTERN[16] = { 0, -1, 7, 4, -1, 9, 7, -1, 12, -1, 9, 4, 7, -1, 2, 4 };

static double freq(int semi) { return 220.0 * pow(2.0, semi / 12.0); }

static void level(cairo_t* cr, int l) { double v = l / 15.0; cairo_set_source_rgb(cr, v, v, v); }

// 5x7 pixel font for the characters the demo prints
struct Glyph { char c; const char* rows[7]; };
static const Glyph FONT[] = {
    {'s', {".....", ".....", ".####", "#....", ".###.", "....#", "####."}},
    {'r', {".....", ".....", "#.##.", "##..#", "#....", "#....", "#...."}},
    {'t', {".#...", ".#...", "####.", ".#...", ".#...", ".#..#", "..##."}},
    {'-', {".....", ".....", ".....", "####.", ".....", ".....", "....."}},
    {'m', {".....", ".....", "##.#.", "#.#.#", "#.#.#", "#.#.#", "#.#.#"}},
    {'o', {".....", ".....", ".###.", "#...#", "#...#", "#...#", ".###."}},
    {'d', {"....#", "....#", ".####", "#...#", "#...#", "#...#", ".####"}},
    {'e', {".....", ".....", ".###.", "#...#", "#####", "#....", ".###."}},
    {'p', {".....", "####.", "#...#", "#...#", "####.", "#....", "#...."}},
    {'b', {"#....", "#....", "####.", "#...#", "#...#", "#...#", "####."}},
    {'0', {".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###."}},
    {'1', {"..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."}},
    {'2', {".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"}},
    {'3', {"####.", "....#", "....#", ".###.", "....#", "....#", "####."}},
    {'4', {"...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."}},
    {'5', {"#####", "#....", "####.", "....#", "....#", "#...#", ".###."}},
    {'6', {".###.", "#....", "#....", "####.", "#...#", "#...#", ".###."}},
    {'7', {"#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..."}},
    {'8', {".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."}},
    {'9', {".###.", "#...#", "#...#", ".####", "....#", "....#", ".###."}},
};

static void text(cairo_t* cr, int x, int y, const char* str) {
    for (; *str; str++, x += 6) {
        for (const Glyph& g : FONT) {
            if (g.c != *str) continue;
            for (int r = 0; r < 7; r++)
                for (int c = 0; c < 5; c++)
                    if (g.rows[r][c] == '#') cairo_rectangle(cr, x + c, y + r, 1, 1);
        }
    }
    cairo_fill(cr);
}

static void draw(cairo_t* cr, double t) {
    int step = (int)(t / STEP) % 16;
    double phase = fmod(t, STEP) / STEP;
    level(cr, 0); cairo_paint(cr);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    level(cr, 15); text(cr, 1, 1, "srt-mod");
    level(cr, 4);
    char buf[32]; snprintf(buf, sizeof buf, "step %02d 120bpm", step + 1);
    text(cr, 128 - 6 * (int)strlen(buf), 1, buf);

    // step grid: bar height = pitch, brightness = distance from playhead
    for (int i = 0; i < 16; i++) {
        int x = 2 + i * 8;
        if (PATTERN[i] < 0) { level(cr, 2); cairo_rectangle(cr, x, 38, 6, 1); cairo_fill(cr); continue; }
        int h = 4 + PATTERN[i] * 2;
        int lv = i == step ? 15 : (abs(i - step) < 2 ? 8 : 4);
        level(cr, lv); cairo_rectangle(cr, x, 39 - h, 6, h); cairo_fill(cr);
    }
    level(cr, 15); cairo_rectangle(cr, 2 + step * 8, 41, 6, 2); cairo_fill(cr);

    // scope of the current pluck
    int semi = PATTERN[step];
    double amp = semi < 0 ? 0 : exp(-phase * 4.0);
    level(cr, 6);
    for (int x = 0; x < W; x++) {
        double y = 54 - 7 * amp * sin(2 * M_PI * x / (semi < 0 ? 32.0 : 3000.0 / freq(semi)));
        cairo_rectangle(cr, x, (int)y, 1, 1);
    }
    cairo_fill(cr);
    level(cr, 2); cairo_rectangle(cr, 0, 63, W * fmod(t, 16 * STEP) / (16 * STEP), 1); cairo_fill(cr);
    cairo_surface_flush(cairo_get_target(cr));
}

static void write_wav(const char* path, const std::vector<int16_t>& pcm) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    uint32_t data = (uint32_t)(pcm.size() * 2), riff = 36 + data, sr = RATE, br = RATE * 4, fmt = 16;
    uint16_t pcmfmt = 1, ch = 2, align = 4, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmt, 4, 1, f); fwrite(&pcmfmt, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f);
    fwrite(&br, 4, 1, f); fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f); fwrite(pcm.data(), 2, pcm.size(), f);
    fclose(f);
}

int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s seconds prefix port [host [streamid]]\n", argv[0]); return 2; }
    double seconds = atof(argv[1]);
    std::string prefix = argv[2];
    StreamConfig cfg;
    cfg.port = atoi(argv[3]);
    if (argc > 4) cfg.host = argv[4];
    if (argc > 5) cfg.streamid = argv[5];

    srt_startup();
    srt_setloglevel(2);
    std::vector<int16_t> wav;
    {
        StreamSender sender("screen", cfg);
        if (!sender.ok()) return 1;
        AudioSource audio(2, RATE, RATE);
        sender.set_audio(&audio);
        std::atomic<bool> run{true};
        std::mutex wav_mtx;

        std::thread jack([&] {
            const int N = 128;
            std::vector<float> l(N), r(N);
            float* planes[2] = { l.data(), r.data() };
            long n = 0;
            auto next = std::chrono::steady_clock::now();
            while (run) {
                for (int i = 0; i < N; i++, n++) {
                    double t = (double)n / RATE;
                    int step = (int)(t / STEP) % 16;
                    double ph = fmod(t, STEP);
                    double v = 0;
                    if (PATTERN[step] >= 0) {
                        double f = freq(PATTERN[step]);
                        v = 0.35 * exp(-ph * 30) * (sin(2 * M_PI * f * ph) + 0.3 * sin(4 * M_PI * f * ph));
                    }
                    l[i] = (float)v; r[i] = (float)(v * 0.8);
                }
                audio.ring.push_interleaved(planes, 2, N);
                {
                    std::lock_guard<std::mutex> g(wav_mtx);
                    for (int i = 0; i < N; i++) {
                        wav.push_back((int16_t)lrintf(l[i] * 32767));
                        wav.push_back((int16_t)lrintf(r[i] * 32767));
                    }
                }
                next += std::chrono::nanoseconds((long long)N * 1000000000LL / RATE);
                std::this_thread::sleep_until(next);
            }
        });

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
        cairo_t* cr = cairo_create(surf);
        FILE* raw = fopen((prefix + ".gray").c_str(), "wb");
        std::vector<uint8_t> luma(W * H);
        auto start = std::chrono::steady_clock::now();
        auto next = start;
        for (int frame = 0; frame < seconds * 60; frame++) {
            draw(cr, frame / 60.0);
            const unsigned char* d = cairo_image_surface_get_data(surf);
            int stride = cairo_image_surface_get_stride(surf);
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    uint32_t p = *(const uint32_t*)(d + y * stride + x * 4);
                    uint32_t rr = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
                    luma[y * W + x] = (uint8_t)((rr * 77 + g * 150 + b * 29 + 128) >> 8);
                }
            fwrite(luma.data(), 1, luma.size(), raw);
            sender.submit_luma(luma.data(), W, H);
            if (frame % 60 == 0) fprintf(stderr, "t=%ds clients=%d\n", frame / 60, sender.clients());
            next += std::chrono::microseconds(16667);
            std::this_thread::sleep_until(next);
        }
        fclose(raw);
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        run = false;
        jack.join();
        sender.set_audio(nullptr);
    }
    srt_cleanup();
    write_wav((prefix + ".wav").c_str(), wav);
    return 0;
}
