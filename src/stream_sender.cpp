#include "stream_sender.h"

#include "h264_enc.h"
#include "lpcm.h"
#include "ts_mux.h"

#include <srt/srt.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>

#define MSG(contents) \
    std::cerr << "srt-mod: " << contents << "\n"

int64_t monotonic_us() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

// presentation timestamps run slightly ahead of the PCR so receivers that
// slave to the PCR (VLC) have a small decode margin
static const int64_t PTS_OFFSET_US = 20000;
static const int64_t TABLES_INTERVAL_US = 100000;   // PAT/PMT
static const int64_t PCR_INTERVAL_US = 40000;       // max gap between PCRs
static const int64_t REPEAT_INTERVAL_US = 100000;   // resend picture when idle
static const int64_t RECONNECT_INTERVAL_US = 1000000;
static const int64_t AUDIO_BLOCK_US = 10000;         // audio PES duration
static const size_t SRT_CHUNK = 7 * TS_PACKET_SIZE; // 1316

// Timestamps count from the sender's creation (plus one second, so early
// audio anchored slightly in the past never goes negative). The 33-bit PTS
// wraps after ~26.5 hours, which receivers handle as a normal wrap.
static const int64_t CLOCK_ORIGIN_OFFSET_US = 1000000;

struct StreamSender::Impl {
    SRTSOCKET listener = SRT_INVALID_SOCK;
    int listen_eid = -1;
    SRTSOCKET caller = SRT_INVALID_SOCK;
    bool caller_connected = false;
    int64_t next_connect_us = 0;
    std::vector<SRTSOCKET> peers;

    std::unique_ptr<H264Encoder> enc;
    std::unique_ptr<LpcmPacker> packer;
    TsMuxer mux{false};

    std::vector<uint8_t> latest;        // last received frame
    int latest_w = 0, latest_h = 0;
    bool have_latest = false;
    int64_t last_video_us = 0;
    int64_t last_pcr_us = 0;
    int64_t last_tables_us = 0;
    int64_t last_idr_us = 0;
    bool need_idr = true;
    bool need_tables = true;

    // audio timing
    AudioSource* audio_seen = nullptr;
    int64_t audio_base_us = 0;
    uint64_t audio_samples = 0;
    std::vector<float> audio_buf;
    std::vector<uint8_t> audio_frame;

    std::vector<uint8_t> au;
    std::vector<uint8_t> ts;

    int64_t origin_us = 0;
    uint64_t to_90k(int64_t us) const {
        return (uint64_t)(us - origin_us + CLOCK_ORIGIN_OFFSET_US) * 9 / 100;
    }
    uint64_t to_27m(int64_t us) const {
        return (uint64_t)(us - origin_us + CLOCK_ORIGIN_OFFSET_US) * 27;
    }
};

static void apply_options(SRTSOCKET s, const StreamConfig& cfg) {
    int no = 0;
    int live = SRTT_LIVE;
    int latency = cfg.latency_ms;
    srt_setsockflag(s, SRTO_TRANSTYPE, &live, sizeof live);
    srt_setsockflag(s, SRTO_SNDSYN, &no, sizeof no);
    srt_setsockflag(s, SRTO_RCVSYN, &no, sizeof no);
    srt_setsockflag(s, SRTO_LATENCY, &latency, sizeof latency);
    if (!cfg.host.empty() && !cfg.streamid.empty()) {
        srt_setsockflag(s, SRTO_STREAMID, cfg.streamid.c_str(), (int)cfg.streamid.size());
    }
}

StreamSender::StreamSender(const std::string& name, const StreamConfig& config)
: impl(new Impl), sender_name(name), cfg(config)
{
    impl->origin_us = monotonic_us();
    if (cfg.host.empty()) {
        impl->listener = srt_create_socket();
        if (impl->listener == SRT_INVALID_SOCK) {
            MSG("\"" << name << "\": srt_create_socket failed: " << srt_getlasterror_str());
            return;
        }
        apply_options(impl->listener, cfg);
        int yes = 1;
        srt_setsockflag(impl->listener, SRTO_REUSEADDR, &yes, sizeof yes);

        sockaddr_in sa;
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_port = htons((uint16_t)cfg.port);
        if (inet_pton(AF_INET, cfg.bind.c_str(), &sa.sin_addr) != 1) {
            sa.sin_addr.s_addr = INADDR_ANY;
        }
        if (srt_bind(impl->listener, (sockaddr*)&sa, sizeof sa) == SRT_ERROR ||
            srt_listen(impl->listener, cfg.max_clients) == SRT_ERROR) {
            MSG("\"" << name << "\": cannot listen on port " << cfg.port << ": "
                << srt_getlasterror_str());
            srt_close(impl->listener);
            impl->listener = SRT_INVALID_SOCK;
            return;
        }
        // poll for pending connections instead of calling srt_accept blindly
        // (libsrt logs an error for every empty non-blocking accept)
        impl->listen_eid = srt_epoll_create();
        int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
        srt_epoll_add_usock(impl->listen_eid, impl->listener, &events);
    }

    started = true;
    worker = std::thread(&StreamSender::run, this);
    MSG("sender \"" << name << "\" ready at " << url());
}

StreamSender::~StreamSender() {
    if (started) {
        {
            std::lock_guard<std::mutex> lock(frame_mtx);
            stopping = true;
        }
        frame_cv.notify_all();
        worker.join();
    }
    for (SRTSOCKET s : impl->peers) srt_close(s);
    if (impl->caller != SRT_INVALID_SOCK) srt_close(impl->caller);
    if (impl->listen_eid >= 0) srt_epoll_release(impl->listen_eid);
    if (impl->listener != SRT_INVALID_SOCK) srt_close(impl->listener);
    if (started) MSG("sender \"" << sender_name << "\" destroyed");
}

std::string StreamSender::url() const {
    if (cfg.host.empty()) {
        return "srt://<norns-ip>:" + std::to_string(cfg.port) + " (listener)";
    }
    return "srt://" + cfg.host + ":" + std::to_string(cfg.port) + " (caller)";
}

uint8_t* StreamSender::begin_frame(int width, int height) {
    int divisor = std::max(1, cfg.fps_divisor);
    if (++frame_counter < divisor) return nullptr;
    frame_counter = 0;
    if (width <= 0 || height <= 0) return nullptr;
    frame_mtx.lock();
    size_t bytes = (size_t)width * height;
    if (pending.size() != bytes) pending.resize(bytes);
    pending_w = width;
    pending_h = height;
    return pending.data();
}

void StreamSender::commit_frame() {
    pending_time_us = monotonic_us();
    frame_ready = true;
    frame_mtx.unlock();
    frame_cv.notify_one();
}

void StreamSender::submit_luma(const uint8_t* luma, int width, int height) {
    uint8_t* dst = begin_frame(width, height);
    if (!dst) return;
    memcpy(dst, luma, (size_t)width * height);
    commit_frame();
}

void StreamSender::set_audio(AudioSource* src) {
    std::lock_guard<std::mutex> lock(audio_mtx);
    audio = src;
}

void StreamSender::run() {
    Impl& d = *impl;
    std::vector<uint8_t> frame;
    int frame_w = 0, frame_h = 0;
    int64_t frame_time = 0;

    while (true) {
        bool got_frame = false;
        {
            std::unique_lock<std::mutex> lock(frame_mtx);
            frame_cv.wait_for(lock, std::chrono::milliseconds(5),
                              [this] { return frame_ready || stopping; });
            if (stopping) break;
            if (frame_ready) {
                frame.swap(pending);
                frame_w = pending_w;
                frame_h = pending_h;
                frame_time = pending_time_us;
                frame_ready = false;
                got_frame = true;
            }
        }
        const int64_t now = monotonic_us();

        //
        // connection management
        //
        if (d.listener != SRT_INVALID_SOCK) {
            SRT_EPOLL_EVENT ev[1];
            while ((int)d.peers.size() < cfg.max_clients &&
                   srt_epoll_uwait(d.listen_eid, ev, 1, 0) > 0) {
                sockaddr_storage sa;
                int salen = sizeof sa;
                SRTSOCKET s = srt_accept(d.listener, (sockaddr*)&sa, &salen);
                if (s == SRT_INVALID_SOCK) break;
                char host[NI_MAXHOST] = "?";
                getnameinfo((sockaddr*)&sa, salen, host, sizeof host, nullptr, 0, NI_NUMERICHOST);
                MSG("\"" << sender_name << "\": client connected from " << host);
                d.peers.push_back(s);
                d.need_idr = d.need_tables = true;
            }
        } else if (!cfg.host.empty()) {
            if (d.caller != SRT_INVALID_SOCK) {
                SRT_SOCKSTATUS st = srt_getsockstate(d.caller);
                if (st == SRTS_CONNECTED && !d.caller_connected) {
                    d.caller_connected = true;
                    d.peers.push_back(d.caller);
                    d.need_idr = d.need_tables = true;
                    MSG("\"" << sender_name << "\": connected to " << cfg.host << ":" << cfg.port);
                } else if (st == SRTS_BROKEN || st == SRTS_CLOSED || st == SRTS_NONEXIST) {
                    if (!d.caller_connected) {
                        srt_close(d.caller);
                        d.caller = SRT_INVALID_SOCK;
                        d.next_connect_us = now + RECONNECT_INTERVAL_US;
                    }
                    // a connected caller that broke is removed with the peers below
                }
            }
            if (d.caller == SRT_INVALID_SOCK && now >= d.next_connect_us) {
                d.next_connect_us = now + RECONNECT_INTERVAL_US;
                addrinfo hints, *res = nullptr;
                memset(&hints, 0, sizeof hints);
                hints.ai_family = AF_INET;
                hints.ai_socktype = SOCK_DGRAM;
                std::string port = std::to_string(cfg.port);
                if (getaddrinfo(cfg.host.c_str(), port.c_str(), &hints, &res) == 0 && res) {
                    d.caller = srt_create_socket();
                    apply_options(d.caller, cfg);
                    if (srt_connect(d.caller, res->ai_addr, (int)res->ai_addrlen) == SRT_ERROR &&
                        srt_getsockstate(d.caller) != SRTS_CONNECTING) {
                        srt_close(d.caller);
                        d.caller = SRT_INVALID_SOCK;
                    }
                    freeaddrinfo(res);
                }
            }
        }
        for (size_t i = 0; i < d.peers.size();) {
            SRT_SOCKSTATUS st = srt_getsockstate(d.peers[i]);
            if (st == SRTS_BROKEN || st == SRTS_CLOSED || st == SRTS_NONEXIST) {
                MSG("\"" << sender_name << "\": client disconnected");
                if (d.peers[i] == d.caller) {
                    d.caller = SRT_INVALID_SOCK;
                    d.caller_connected = false;
                    d.next_connect_us = now + RECONNECT_INTERVAL_US;
                }
                srt_close(d.peers[i]);
                d.peers.erase(d.peers.begin() + i);
            } else {
                i++;
            }
        }
        client_count.store((int)d.peers.size());

        if (got_frame) {
            d.latest.swap(frame);
            d.latest_w = frame_w;
            d.latest_h = frame_h;
            d.have_latest = true;
        }

        //
        // audio source changes
        //
        std::unique_lock<std::mutex> audio_lock(audio_mtx);
        if (audio != d.audio_seen) {
            d.audio_seen = audio;
            d.packer.reset(audio ? new LpcmPacker(audio->channels, audio->rate, cfg.audio_bits) : nullptr);
            if (d.packer && !d.packer->ok()) {
                MSG("\"" << sender_name << "\": audio sample rate " << audio->rate
                    << " Hz unsupported (LPCM needs 48, 96 or 192 kHz), audio disabled");
                d.packer.reset();
            }
            d.mux.set_audio(d.packer != nullptr);
            d.audio_base_us = 0;
            d.need_tables = true;
        }

        if (d.peers.empty()) {
            if (audio) audio->ring.discard();
            d.audio_base_us = 0;
            continue;
        }

        d.ts.clear();

        if (d.need_tables || now - d.last_tables_us >= TABLES_INTERVAL_US) {
            d.mux.write_tables(d.ts);
            d.last_tables_us = now;
            d.need_tables = false;
        }

        //
        // video
        //
        bool send_video = got_frame;
        if (!send_video && d.have_latest &&
            (d.need_idr || now - d.last_video_us >= REPEAT_INTERVAL_US)) {
            // nothing new from the screen: repeat the last picture (a P frame
            // of skipped macroblocks, or an IDR for a newly connected peer)
            send_video = true;
            frame_time = now;
        }
        if (send_video && d.have_latest) {
            if (!d.enc || d.enc->width() != d.latest_w || d.enc->height() != d.latest_h) {
                d.enc.reset(new H264Encoder(d.latest_w, d.latest_h, cfg.scale));
                d.need_idr = d.need_tables = true;
            }
            if (d.need_idr || now - d.last_idr_us >= (int64_t)(cfg.gop_seconds * 1e6)) {
                d.enc->force_idr();
            }
            d.au.clear();
            bool idr = d.enc->encode(d.latest.data(), d.au);
            if (idr) {
                d.last_idr_us = now;
                d.need_idr = false;
            }
            d.mux.write_video(d.ts, d.au, d.to_90k(frame_time + PTS_OFFSET_US), d.to_27m(now), idr);
            d.last_video_us = now;
            d.last_pcr_us = now;
        }

        //
        // audio
        //
        if (audio && d.packer) {
            const size_t ch = (size_t)audio->channels;
            size_t avail = audio->ring.readable() / ch;
            if (d.audio_base_us == 0 && avail > 0) {
                // anchor: the oldest buffered sample was captured ~avail frames ago
                d.audio_base_us = now - (int64_t)avail * 1000000 / audio->rate;
                d.audio_samples = 0;
            } else if (d.audio_base_us != 0) {
                // re-anchor if the JACK clock drifted from the system clock
                int64_t expected = d.audio_base_us +
                    (int64_t)((d.audio_samples + avail) * 1000000 / audio->rate);
                if (std::abs(expected - now) > 40000) {
                    d.audio_base_us = now - (int64_t)avail * 1000000 / audio->rate;
                    d.audio_samples = 0;
                }
            }
            const size_t block = (size_t)(audio->rate * AUDIO_BLOCK_US / 1000000);
            d.audio_buf.resize(block * ch);
            while (audio->ring.readable() >= block * ch) {
                audio->ring.pop(d.audio_buf.data(), block * ch);
                int64_t t = d.audio_base_us + (int64_t)(d.audio_samples * 1000000 / audio->rate);
                d.packer->pack(d.audio_buf.data(), block, d.audio_frame);
                d.mux.write_audio(d.ts, d.audio_frame, d.to_90k(t + PTS_OFFSET_US));
                d.audio_samples += block;
            }
        }
        audio_lock.unlock();

        if (now - d.last_pcr_us >= PCR_INTERVAL_US) {
            d.mux.write_pcr(d.ts, d.to_27m(now));
            d.last_pcr_us = now;
        }

        //
        // send
        //
        for (size_t i = 0; i < d.peers.size();) {
            SRTSOCKET s = d.peers[i];
            bool dead = false;
            for (size_t off = 0; off < d.ts.size() && !dead; off += SRT_CHUNK) {
                int len = (int)std::min(SRT_CHUNK, d.ts.size() - off);
                if (srt_sendmsg2(s, (const char*)d.ts.data() + off, len, nullptr) == SRT_ERROR) {
                    if (srt_getlasterror(nullptr) == SRT_EASYNCSND) {
                        // send buffer full: this peer lost data, so the
                        // next frame must be self-contained
                        d.need_idr = true;
                    } else {
                        dead = true;
                    }
                }
            }
            if (dead) {
                MSG("\"" << sender_name << "\": client disconnected (" << srt_getlasterror_str() << ")");
                if (s == d.caller) {
                    d.caller = SRT_INVALID_SOCK;
                    d.caller_connected = false;
                    d.next_connect_us = now + RECONNECT_INTERVAL_US;
                }
                srt_close(s);
                d.peers.erase(d.peers.begin() + i);
                client_count.store((int)d.peers.size());
            } else {
                i++;
            }
        }
    }
}
