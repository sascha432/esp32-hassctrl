#pragma once

// The text of RAOP (AirPlay 1) the receiver reads and writes, without the network: the RTSP
// request head, the SDP of ANNOUNCE, the numbers in the headers of SETUP, RECORD and FLUSH, the
// text and DMAP bodies of SET_PARAMETER, base64, the volume in dB. Pure functions on views into
// the caller's buffer, tested on the PC (host/tests/airplay_test.cpp).

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace hc::airplay::detail {

constexpr size_t kMaxHeaders = 24;

struct Header {
    std::string_view name;
    std::string_view value;
};

// An RTSP request as it came: views into the caller's buffer, valid as long as it is.
struct Request {
    std::string_view method; // "OPTIONS", "ANNOUNCE", ...
    std::string_view uri;
    Header headers[kMaxHeaders];
    size_t header_count = 0;
    size_t content_length = 0;
    // the bytes of the head (request line, headers, the blank line); the body follows
    size_t head_size = 0;

    // a header's value (the name in any case), empty without one
    std::string_view header(std::string_view name) const;
};

enum class Parse : uint8_t { Incomplete, Done, Bad };

// The head of the request at the start of `data`: Incomplete until its blank line came; Bad for
// one that is not RTSP, has more than kMaxHeaders headers or a Content-Length that is no number.
Parse parse_request(std::string_view data, Request &out);

enum class Codec : uint8_t { None, Alac, Pcm };

// What RAOP needs of the SDP of ANNOUNCE.
struct Announce {
    Codec codec = Codec::None;
    // ALAC's a=fmtp, "96 352 0 16 40 10 14 2 255 0 0 44100": the payload type, the frames of a
    // packet and the decoder's settings
    uint32_t fmtp[12] = {};
    size_t fmtp_count = 0;
    uint32_t rate = 44100;
    uint8_t channels = 2;
    uint8_t bits = 16;
    // base64 as it came (without padding); empty: not encrypted
    std::string_view rsaaeskey;
    std::string_view aesiv;

    // the frames of an audio packet (ALAC's fmtp; PCM: what the sender puts in, 352)
    uint32_t frames_per_packet() const;
};

// false without a codec RAOP plays (ALAC, or L16 PCM) or with ALAC settings that do not fit
// 16 bit with one or two channels
bool parse_announce(std::string_view sdp, Announce &out);

// ALAC's "magic cookie" (ALACSpecificConfig, 24 bytes, big endian) for the decoder, from the fmtp
void alac_cookie(const Announce &announce, uint8_t (&out)[24]);

// The number after `key=` in a header like Transport ("...;control_port=6001;timing_port=6002")
// or RTP-Info ("seq=1234;rtptime=5678"); false without one.
bool header_number(std::string_view value, std::string_view key, uint32_t &out);

// A line "name: value" of SET_PARAMETER's text/parameters: "volume: -11.25"; false without one.
bool parameter_float(std::string_view body, std::string_view name, float &out);
// "progress: 1234/5678/9012": the RTP times of the track's start, of now and of its end
bool parse_progress(std::string_view body, uint32_t &start, uint32_t &now, uint32_t &end);

// The track in SET_PARAMETER's application/x-dmap-tagged body (the fields of its "mlit");
// views into the body, empty where it has none. false for a body that is no DMAP.
struct Track {
    std::string_view title;  // minm
    std::string_view artist; // asar
    std::string_view album;  // asal
};
bool parse_dmap(std::string_view body, Track &out);

// base64 (RFC 4648; the senders leave the padding out): the bytes written, -1 for input that is
// no base64 or does not fit `size`.
int base64_decode(std::string_view in, uint8_t *out, size_t size);
// without padding (as Apple-Response wants it), 0-terminated: the characters, 0 when `out_size`
// is too small
size_t base64_encode(const uint8_t *in, size_t size, char *out, size_t out_size);

// The sender's volume: -144 dB is its mute, else -30 (its slider at the bottom) to 0 dB (top),
// the slider's position as the device's 0..100.
constexpr float kMuteDb = -144.0f;
uint8_t volume_percent(float db);
// the device's volume as the sender's: 0 is -30 dB (its slider at the bottom, not its mute)
float volume_db(uint8_t percent);

} // namespace hc::airplay::detail
