// Live SRT check without norns: animated 128x64 test picture + 1 kHz tone.
//   stream_fake [port] [seconds] [host]   (host given => caller mode)
#include "stream_sender.h"

#include <srt/srt.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

int main(int argc, char** argv) {
    StreamConfig cfg;
    cfg.port = argc > 1 ? atoi(argv[1]) : 9000;
    double seconds = argc > 2 ? atof(argv[2]) : 10;
    if (argc > 3) cfg.host = argv[3];
    if (argc > 4) cfg.streamid = argv[4];
    const char* sc = getenv("SCALE");
    if (sc) cfg.scale = atoi(sc);

    srt_startup();
    srt_setloglevel(getenv("SRT_LOGLEVEL") ? atoi(getenv("SRT_LOGLEVEL")) : 3);
    {
        StreamSender sender("screen", cfg);
        if (!sender.ok()) return 1;
        AudioSource audio(2, 48000, 48000);
        if (!getenv("NOAUDIO")) sender.set_audio(&audio);

        std::atomic<bool> run{true};
        // fake JACK: 128-frame periods
        std::thread jack([&] {
            std::vector<float> l(128), r(128);
            float* planes[2] = { l.data(), r.data() };
            long n = 0;
            auto next = std::chrono::steady_clock::now();
            while (run) {
                for (int i = 0; i < 128; i++, n++) {
                    l[i] = 0.3f * sinf(2 * (float)M_PI * 1000 * n / 48000.0f);
                    r[i] = 0.3f * sinf(2 * (float)M_PI * 500 * n / 48000.0f);
                }
                if (!audio.ring.push_interleaved(planes, 2, 128)) audio.overruns++;
                next += std::chrono::microseconds(128 * 1000000 / 48000);
                std::this_thread::sleep_until(next);
            }
        });

        std::vector<uint8_t> px(128 * 64);
        auto start = std::chrono::steady_clock::now();
        auto next = start;
        for (int t = 0;; t++) {
            if (std::chrono::steady_clock::now() - start > std::chrono::duration<double>(seconds)) break;
            for (int y = 0; y < 64; y++)
                for (int x = 0; x < 128; x++) {
                    int lvl = y < 8 ? (x / 8) & 15 : 0;
                    int cx = (t * 2) % 128, cy = 32 + (int)(20 * sin(t * 0.1));
                    if ((x - cx) * (x - cx) + (y - cy) * (y - cy) < 64) lvl = 15;
                    px[y * 128 + x] = (uint8_t)(lvl * 17);
                }
            sender.submit_luma(px.data(), 128, 64);
            if (t % 60 == 0) fprintf(stderr, "t=%ds clients=%d overruns=%u\n", t / 60, sender.clients(), audio.overruns.load());
            next += std::chrono::microseconds(16667);
            std::this_thread::sleep_until(next);
        }
        run = false;
        jack.join();
        sender.set_audio(nullptr);
    }
    srt_cleanup();
    return 0;
}
