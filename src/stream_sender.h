#ifndef __SRT_MOD_STREAM_SENDER_H__
#define __SRT_MOD_STREAM_SENDER_H__

// One SRT output: a worker thread that encodes submitted luma frames and
// pulled audio into an MPEG-TS stream and sends it to every connected SRT
// peer (listener mode) or pushes it to one remote listener (caller mode).

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "spsc_ring.h"

struct StreamConfig {
    int port = 9000;            // listener: local port; caller: remote port
    std::string host;           // caller mode: remote host (empty = listener)
    int latency_ms = 120;       // SRT receiver/sender latency
    int scale = 1;              // integer upscale of the picture
    double gop_seconds = 1.0;   // max interval between IDR frames
    int fps_divisor = 1;        // send every Nth submitted frame
    int audio_bits = 16;        // 16 or 24
    int max_clients = 4;        // listener fan-out limit
    std::string bind = "0.0.0.0";
    std::string streamid;       // caller mode: SRT stream id (MediaMTX, SRS, cloud ingest)
};

// Audio produced by the JACK client; consumed by exactly one StreamSender.
struct AudioSource {
    AudioSource(int ch, int rate_, size_t ring_frames)
    : channels(ch), rate(rate_), ring(ring_frames * ch) {}
    int channels;
    int rate;
    SpscRing ring;
    std::atomic<uint32_t> overruns{0};
};

class StreamSender {
public:
    StreamSender(const std::string& name, const StreamConfig& cfg);
    ~StreamSender();
    StreamSender(const StreamSender&) = delete;
    StreamSender& operator=(const StreamSender&) = delete;

    bool ok() const { return started; }
    const std::string& name() const { return sender_name; }
    const StreamConfig& config() const { return cfg; }

    // Called from the main (Lua) thread. Copies the frame; never blocks on
    // the network. `luma` is width*height 8-bit gray, tightly packed.
    void submit_luma(const uint8_t* luma, int width, int height);
    // Lets the caller convert straight into the pending buffer: returns a
    // width*height buffer to fill, then call commit_frame(). Returns null
    // if this frame is skipped by fps_divisor.
    uint8_t* begin_frame(int width, int height);
    void commit_frame();

    // Attach/detach the audio source (nullptr detaches). Blocks briefly
    // until the worker is no longer reading the previous source.
    void set_audio(AudioSource* src);

    int clients() const { return client_count.load(); }
    std::string url() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    std::string sender_name;
    StreamConfig cfg;
    bool started = false;
    std::atomic<int> client_count{0};

    std::mutex frame_mtx;
    std::condition_variable frame_cv;
    std::vector<uint8_t> pending;
    int pending_w = 0, pending_h = 0;
    int64_t pending_time_us = 0;
    bool frame_ready = false;
    bool stopping = false;
    int frame_counter = 0;

    std::mutex audio_mtx;
    AudioSource* audio = nullptr;

    std::thread worker;
    void run();
};

int64_t monotonic_us();

#endif
