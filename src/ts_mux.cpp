#include "ts_mux.h"

#include <cstring>

uint32_t mpeg_crc32(const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i << 24;
            for (int k = 0; k < 8; k++) {
                c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : (c << 1);
            }
            table[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc = (crc << 8) ^ table[((crc >> 24) ^ data[i]) & 0xff];
    }
    return crc;
}

TsMuxer::TsMuxer(bool with_audio_) : with_audio(with_audio_) {
    mpeg_crc32(nullptr, 0); // build the table outside any time-critical path
}

uint8_t& TsMuxer::counter(uint16_t pid) {
    switch (pid) {
        case 0: return cc[0];
        case PID_PMT: return cc[1];
        case PID_VIDEO: return cc[2];
        default: return cc[3];
    }
}

static void put_header(uint8_t* p, bool pusi, uint16_t pid, uint8_t afc, uint8_t cc) {
    p[0] = 0x47;
    p[1] = (uint8_t)((pusi ? 0x40 : 0) | ((pid >> 8) & 0x1f));
    p[2] = (uint8_t)(pid & 0xff);
    p[3] = (uint8_t)((afc << 4) | (cc & 0x0f));
}

static int put_pcr(uint8_t* p, uint64_t pcr) {
    uint64_t base = (pcr / 300) & 0x1FFFFFFFFull;
    uint32_t ext = (uint32_t)(pcr % 300);
    p[0] = (uint8_t)(base >> 25);
    p[1] = (uint8_t)(base >> 17);
    p[2] = (uint8_t)(base >> 9);
    p[3] = (uint8_t)(base >> 1);
    p[4] = (uint8_t)(((base & 1) << 7) | 0x7e | ((ext >> 8) & 1));
    p[5] = (uint8_t)(ext & 0xff);
    return 6;
}

void TsMuxer::write_section(std::vector<uint8_t>& out, uint16_t pid,
                            const std::vector<uint8_t>& section) {
    uint8_t pkt[TS_PACKET_SIZE];
    memset(pkt, 0xff, sizeof pkt);
    uint8_t& c = counter(pid);
    put_header(pkt, true, pid, 1, c);
    c = (c + 1) & 15;
    pkt[4] = 0; // pointer_field
    memcpy(pkt + 5, section.data(), section.size()); // always < 183 bytes here
    out.insert(out.end(), pkt, pkt + TS_PACKET_SIZE);
}

static void finish_section(std::vector<uint8_t>& s) {
    // section_length counts everything after the length field, incl. CRC
    size_t section_length = s.size() - 3 + 4;
    s[1] = (uint8_t)(0xB0 | ((section_length >> 8) & 0x0f));
    s[2] = (uint8_t)(section_length & 0xff);
    uint32_t crc = mpeg_crc32(s.data(), s.size());
    s.push_back((uint8_t)(crc >> 24));
    s.push_back((uint8_t)(crc >> 16));
    s.push_back((uint8_t)(crc >> 8));
    s.push_back((uint8_t)crc);
}

void TsMuxer::write_tables(std::vector<uint8_t>& out) {
    // PAT
    std::vector<uint8_t> pat = {
        0x00, 0, 0,             // table_id, section_length (patched)
        0x00, 0x01,             // transport_stream_id
        0xC1,                   // version 0, current_next 1
        0x00, 0x00,             // section_number, last_section_number
        0x00, 0x01,             // program_number 1
        (uint8_t)(0xE0 | (PID_PMT >> 8)), (uint8_t)(PID_PMT & 0xff),
    };
    finish_section(pat);
    write_section(out, 0, pat);

    // PMT
    std::vector<uint8_t> pmt = {
        0x02, 0, 0,             // table_id, section_length (patched)
        0x00, 0x01,             // program_number
        (uint8_t)(0xC1 | (pmt_version << 1)),
        0x00, 0x00,
        (uint8_t)(0xE0 | (PID_VIDEO >> 8)), (uint8_t)(PID_VIDEO & 0xff), // PCR_PID
    };
    if (with_audio) {
        // program registration "HDMV": stream_type 0x80 is then Blu-ray LPCM
        const uint8_t prog_info[] = { 0xF0, 0x06, 0x05, 0x04, 'H', 'D', 'M', 'V' };
        pmt.insert(pmt.end(), prog_info, prog_info + sizeof prog_info);
    } else {
        pmt.push_back(0xF0);
        pmt.push_back(0x00);    // program_info_length 0
    }
    // H.264 video
    const uint8_t video[] = {
        0x1B, (uint8_t)(0xE0 | (PID_VIDEO >> 8)), (uint8_t)(PID_VIDEO & 0xff), 0xF0, 0x00,
    };
    pmt.insert(pmt.end(), video, video + sizeof video);
    if (with_audio) {
        const uint8_t audio[] = {
            0x80, (uint8_t)(0xE0 | (PID_AUDIO >> 8)), (uint8_t)(PID_AUDIO & 0xff), 0xF0, 0x00,
        };
        pmt.insert(pmt.end(), audio, audio + sizeof audio);
    }
    finish_section(pmt);
    write_section(out, PID_PMT, pmt);
}

void TsMuxer::write_pes(std::vector<uint8_t>& out, uint16_t pid, uint8_t stream_id,
                        const std::vector<uint8_t>& payload, uint64_t pts,
                        bool bounded_length, bool has_pcr, uint64_t pcr,
                        bool random_access) {
    uint8_t hdr[14];
    size_t pes_len = 3 + 5 + payload.size(); // after PES_packet_length field
    if (!bounded_length && pes_len > 0xffff) pes_len = 0;
    pts &= 0x1FFFFFFFFull;
    hdr[0] = 0; hdr[1] = 0; hdr[2] = 1;
    hdr[3] = stream_id;
    hdr[4] = (uint8_t)(pes_len >> 8);
    hdr[5] = (uint8_t)pes_len;
    hdr[6] = 0x84;              // '10', data_alignment_indicator
    hdr[7] = 0x80;              // PTS only
    hdr[8] = 5;                 // PES_header_data_length
    hdr[9] = (uint8_t)(0x21 | ((pts >> 29) & 0x0e));
    hdr[10] = (uint8_t)(pts >> 22);
    hdr[11] = (uint8_t)(((pts >> 14) & 0xfe) | 1);
    hdr[12] = (uint8_t)(pts >> 7);
    hdr[13] = (uint8_t)(((pts << 1) & 0xfe) | 1);

    const size_t total = sizeof hdr + payload.size();
    size_t pos = 0;
    bool first = true;
    uint8_t& c = counter(pid);

    while (pos < total) {
        uint8_t pkt[TS_PACKET_SIZE];
        uint8_t af[TS_PACKET_SIZE];
        int af_len = -1; // bytes of adaptation field after its length byte

        if (first && (has_pcr || random_access)) {
            af[0] = (uint8_t)((random_access ? 0x40 : 0) | (has_pcr ? 0x10 : 0));
            af_len = 1;
            if (has_pcr) af_len += put_pcr(af + 1, pcr);
        }
        size_t room = 184 - (af_len >= 0 ? 1 + af_len : 0);
        size_t remaining = total - pos;
        if (remaining < room) {
            size_t stuff = room - remaining;
            if (af_len < 0) {
                if (stuff == 1) {
                    af_len = 0;
                } else {
                    af[0] = 0;
                    memset(af + 1, 0xff, stuff - 2);
                    af_len = (int)stuff - 1;
                }
            } else {
                memset(af + af_len, 0xff, stuff);
                af_len += (int)stuff;
            }
            room = remaining;
        }

        put_header(pkt, first, pid, af_len >= 0 ? 3 : 1, c);
        c = (c + 1) & 15;
        size_t o = 4;
        if (af_len >= 0) {
            pkt[o++] = (uint8_t)af_len;
            memcpy(pkt + o, af, af_len);
            o += af_len;
        }
        // copy `room` bytes of header+payload starting at pos
        size_t n = room;
        while (n > 0) {
            if (pos < sizeof hdr) {
                size_t k = sizeof hdr - pos;
                if (k > n) k = n;
                memcpy(pkt + o, hdr + pos, k);
                o += k; pos += k; n -= k;
            } else {
                size_t k = n;
                memcpy(pkt + o, payload.data() + (pos - sizeof hdr), k);
                o += k; pos += k; n -= k;
            }
        }
        out.insert(out.end(), pkt, pkt + TS_PACKET_SIZE);
        first = false;
    }
}

void TsMuxer::write_video(std::vector<uint8_t>& out, const std::vector<uint8_t>& au,
                          uint64_t pts, uint64_t pcr, bool random_access) {
    write_pes(out, PID_VIDEO, 0xE0, au, pts, false, true, pcr, random_access);
}

void TsMuxer::write_audio(std::vector<uint8_t>& out, const std::vector<uint8_t>& frame,
                          uint64_t pts) {
    write_pes(out, PID_AUDIO, 0xBD, frame, pts, true, false, 0, false);
}

void TsMuxer::write_pcr(std::vector<uint8_t>& out, uint64_t pcr) {
    uint8_t pkt[TS_PACKET_SIZE];
    memset(pkt, 0xff, sizeof pkt);
    // adaptation field only: continuity counter is not incremented
    put_header(pkt, false, PID_VIDEO, 2, (uint8_t)(counter(PID_VIDEO) - 1));
    pkt[4] = 183;
    pkt[5] = 0x10;
    put_pcr(pkt + 6, pcr);
    out.insert(out.end(), pkt, pkt + TS_PACKET_SIZE);
}
