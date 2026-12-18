#ifndef __SRT_MOD_TS_MUX_H__
#define __SRT_MOD_TS_MUX_H__

// Minimal MPEG-2 transport stream muxer: one program, one H.264 video
// elementary stream (PCR carrier) and an optional LPCM audio stream.

#include <cstddef>
#include <cstdint>
#include <vector>

static const int TS_PACKET_SIZE = 188;

class TsMuxer {
public:
    static const uint16_t PID_PMT = 0x1000;
    static const uint16_t PID_VIDEO = 0x100;
    static const uint16_t PID_AUDIO = 0x101;

    explicit TsMuxer(bool with_audio);

    // Each call appends whole 188-byte packets to `out`.
    void write_tables(std::vector<uint8_t>& out);
    // pts in 90 kHz units, pcr in 27 MHz units.
    void write_video(std::vector<uint8_t>& out, const std::vector<uint8_t>& au,
                     uint64_t pts, uint64_t pcr, bool random_access);
    void write_audio(std::vector<uint8_t>& out, const std::vector<uint8_t>& frame,
                     uint64_t pts);
    // adaptation-field-only packet carrying a PCR on the video PID; keeps
    // receivers' clocks running while the screen isn't being updated.
    void write_pcr(std::vector<uint8_t>& out, uint64_t pcr);

    void set_audio(bool on) { if (on != with_audio) { with_audio = on; pmt_version = (pmt_version + 1) & 31; } }
    bool has_audio() const { return with_audio; }

private:
    void write_pes(std::vector<uint8_t>& out, uint16_t pid, uint8_t stream_id,
                   const std::vector<uint8_t>& payload, uint64_t pts,
                   bool bounded_length, bool has_pcr, uint64_t pcr,
                   bool random_access);
    void write_section(std::vector<uint8_t>& out, uint16_t pid,
                       const std::vector<uint8_t>& section);

    bool with_audio;
    uint8_t pmt_version = 0;
    uint8_t cc[4] = {0, 0, 0, 0}; // continuity counters: PAT, PMT, video, audio
    uint8_t& counter(uint16_t pid);
};

uint32_t mpeg_crc32(const uint8_t* data, size_t len);

#endif
