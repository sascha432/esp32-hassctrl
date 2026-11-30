// components/airplay/src/protocol.cpp and clock.cpp: RAOP's text (RTSP, SDP, SET_PARAMETER, DMAP,
// base64, the volume) and the sender's clock, the sync anchor and the playout's correction.

#include <cmath>
#include <cstring>
#include <string>

#include "check.hpp"
#include "clock.hpp"
#include "protocol.hpp"

using namespace hc::airplay::detail;

namespace {

// what iTunes and iOS send (shairport-sync's notes, a capture of the Music app)
constexpr const char kAnnounce[] = "ANNOUNCE rtsp://192.168.0.212/3413821438 RTSP/1.0\r\n"
                                   "CSeq: 3\r\n"
                                   "Content-Type: application/sdp\r\n"
                                   "Content-Length: 348\r\n"
                                   "User-Agent: AirPlay/690.7.1\r\n"
                                   "DACP-ID: 14413BE4996FEA4D\r\n"
                                   "Active-Remote: 2543110914\r\n"
                                   "\r\n";

constexpr const char kSdp[] = "v=0\r\n"
                              "o=iTunes 3413821438 0 IN IP4 192.168.0.30\r\n"
                              "s=iTunes\r\n"
                              "c=IN IP4 192.168.0.212\r\n"
                              "t=0 0\r\n"
                              "m=audio 0 RTP/AVP 96\r\n"
                              "a=rtpmap:96 AppleLossless\r\n"
                              "a=fmtp:96 352 0 16 40 10 14 2 255 0 0 44100\r\n"
                              "a=rsaaeskey:VjVbxWcmYgbBbhwBNlCh3K0CMNtWoB844BuiHGUJT51zQS7SDpMnlbBIobsKbfEJ3SCgWHRXjYWf7VQWRYtEcfx7ejA8xDIk5PSBYTvXP5dU2QoGrSBv0leDS6uxlEWuxBq3lIxCxpWO2YswHYKJBt06Uz9P2Fq2hDUwl3qOQ8oXb0OateTKtfXEwHJMprkhsJsGDrIc5W5NJFMAo6zCiM9bGSDeH2nvTlyW6bfI/Q0v0cDGUNeY3ut6fsoafRkfpCwYId+bg3diJh+uzw5htHDyZ2sN+BFYHzEfo8iv4KDxzeya9llqg6fRNQ8d5YjpvTnoeEQ9ye9ivjkBjcAfVw\r\n"
                              "a=aesiv:zcZmAZtqh7uGcEwPXk0QeA\r\n";

std::string text(std::string_view view)
{
    return std::string(view);
}

} // namespace

TEST(airplay_request_head_and_headers)
{
    Request request;
    REQUIRE(parse_request(kAnnounce, request) == Parse::Done);
    CHECK_STR(text(request.method), "ANNOUNCE");
    CHECK_STR(text(request.uri), "rtsp://192.168.0.212/3413821438");
    CHECK(request.content_length == 348);
    CHECK(request.head_size == std::strlen(kAnnounce));
    CHECK_STR(text(request.header("cseq")), "3");
    CHECK_STR(text(request.header("DACP-ID")), "14413BE4996FEA4D");
    CHECK_STR(text(request.header("active-remote")), "2543110914");
    CHECK(request.header("Apple-Challenge").empty());
}

TEST(airplay_request_waits_for_its_blank_line)
{
    Request request;
    CHECK(parse_request("OPTIONS * RTSP/1.0\r\nCSeq: 1\r\n", request) == Parse::Incomplete);
    CHECK(parse_request("", request) == Parse::Incomplete);
    CHECK(parse_request("OPTIONS * RTSP/1.0\nCSeq: 1\n\n", request) == Parse::Done);
    CHECK_STR(text(request.header("CSeq")), "1");
}

TEST(airplay_request_that_is_no_rtsp_is_bad)
{
    Request request;
    CHECK(parse_request("GET / HTTP/1.1\r\nHost: x\r\n\r\n", request) == Parse::Bad);
    CHECK(parse_request("OPTIONS * RTSP/1.0\r\nno colon\r\n\r\n", request) == Parse::Bad);
    CHECK(parse_request("SET_PARAMETER * RTSP/1.0\r\nContent-Length: many\r\n\r\n", request) == Parse::Bad);
    std::string many = "OPTIONS * RTSP/1.0\r\n";
    for (size_t i = 0; i <= kMaxHeaders; i++) {
        many += "X-" + std::to_string(i) + ": 1\r\n";
    }
    many += "\r\n";
    CHECK(parse_request(many, request) == Parse::Bad);
}

TEST(airplay_announce_of_alac)
{
    Announce announce;
    REQUIRE(parse_announce(kSdp, announce));
    CHECK(announce.codec == Codec::Alac);
    CHECK(announce.fmtp_count == 12);
    CHECK(announce.frames_per_packet() == 352);
    CHECK(announce.rate == 44100);
    CHECK(announce.channels == 2);
    CHECK(announce.rsaaeskey.substr(0, 8) == "VjVbxWcm");
    CHECK(announce.rsaaeskey.back() == 'w');
    CHECK_STR(text(announce.aesiv), "zcZmAZtqh7uGcEwPXk0QeA");

    uint8_t cookie[24];
    alac_cookie(announce, cookie);
    const uint8_t expected[24] = {0, 0, 0x01, 0x60, 0, 16, 40, 10, 14, 2, 0, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xac, 0x44};
    CHECK(std::memcmp(cookie, expected, sizeof(cookie)) == 0);
}

TEST(airplay_announce_of_pcm_and_of_what_does_not_play)
{
    Announce announce;
    CHECK(parse_announce("a=rtpmap:96 L16/44100/2\r\n", announce));
    CHECK(announce.codec == Codec::Pcm);
    CHECK(announce.rate == 44100);
    CHECK(announce.channels == 2);
    CHECK(announce.frames_per_packet() == 352);
    CHECK(announce.rsaaeskey.empty());
    // AAC (AirPlay 2's) and ALAC of 24 bit do not play here
    CHECK(!parse_announce("a=rtpmap:96 mpeg4-generic/44100/2\r\n", announce));
    CHECK(!parse_announce("a=rtpmap:96 AppleLossless\r\na=fmtp:96 352 0 24 40 10 14 2 255 0 0 44100\r\n", announce));
    CHECK(!parse_announce("a=rtpmap:96 AppleLossless\r\n", announce));
}

TEST(airplay_header_numbers)
{
    uint32_t value = 0;
    const char *transport = "RTP/AVP/UDP;unicast;interleaved=0-1;mode=record;control_port=6001;timing_port=6002";
    CHECK(header_number(transport, "control_port", value) && value == 6001);
    CHECK(header_number(transport, "timing_port", value) && value == 6002);
    CHECK(!header_number(transport, "server_port", value));
    CHECK(header_number("seq=17393;rtptime=1146572000", "seq", value) && value == 17393);
    CHECK(header_number("seq=17393;rtptime=1146572000", "rtptime", value) && value == 1146572000u);
    // a key inside another one's name does not count
    CHECK(!header_number("myseq=1", "seq", value));
}

TEST(airplay_set_parameter_text)
{
    float volume = 0.0f;
    CHECK(parameter_float("volume: -11.250000\r\n", "volume", volume) && std::fabs(volume + 11.25f) < 0.001f);
    CHECK(parameter_float("volume: -144.000000\r\n", "volume", volume) && volume == kMuteDb);
    CHECK(!parameter_float("progress: 1/2/3\r\n", "volume", volume));
    uint32_t start = 0;
    uint32_t now = 0;
    uint32_t end = 0;
    CHECK(parse_progress("progress: 1146221540/1146549156/1157937380\r\n", start, now, end));
    CHECK(start == 1146221540u && now == 1146549156u && end == 1157937380u);
    CHECK(!parse_progress("progress: 1/2\r\n", start, now, end));
}

TEST(airplay_dmap_track)
{
    // mlit { minm "Engel", asar "Rammstein", asal "Sehnsucht", astm (a number) }
    std::string item;
    auto field = [&item](const char *code, const std::string &value) {
        item += code;
        const uint32_t n = static_cast<uint32_t>(value.size());
        item += static_cast<char>(n >> 24);
        item += static_cast<char>(n >> 16);
        item += static_cast<char>(n >> 8);
        item += static_cast<char>(n);
        item += value;
    };
    field("minm", "Engel");
    field("asar", "Rammstein");
    field("asal", "Sehnsucht");
    field("astm", std::string("\0\4\x93\xe0", 4));
    std::string body;
    const std::string inner = item;
    item.clear();
    field("mlit", inner);
    body = item;
    Track track;
    REQUIRE(parse_dmap(body, track));
    CHECK_STR(text(track.title), "Engel");
    CHECK_STR(text(track.artist), "Rammstein");
    CHECK_STR(text(track.album), "Sehnsucht");
    // a length beyond the body
    body[7] = 0x7f;
    CHECK(!parse_dmap(body, track));
    CHECK(!parse_dmap("abc", track));
}

TEST(airplay_base64_both_ways)
{
    uint8_t out[32];
    // the IV of the SDP above: 16 bytes without padding
    CHECK(base64_decode("zcZmAZtqh7uGcEwPXk0QeA", out, sizeof(out)) == 16);
    CHECK(out[0] == 0xcd && out[15] == 0x78);
    CHECK(base64_decode("zcZmAZtqh7uGcEwPXk0QeA==", out, sizeof(out)) == 16);
    CHECK(base64_decode("zcZmAZtqh7uGcEwPXk0QeA", out, 15) == -1);
    CHECK(base64_decode("not base64!", out, sizeof(out)) == -1);
    char encoded[32];
    const uint8_t bytes[] = {'h', 'a', 's', 's', 'c'};
    CHECK(base64_encode(bytes, sizeof(bytes), encoded, sizeof(encoded)) == 7);
    CHECK_STR(encoded, "aGFzc2M");
    CHECK(base64_encode(bytes, sizeof(bytes), encoded, 7) == 0);
}

TEST(airplay_volume_in_db)
{
    CHECK(volume_percent(0.0f) == 100);
    CHECK(volume_percent(-15.0f) == 50);
    CHECK(volume_percent(-30.0f) == 0);
    CHECK(volume_percent(kMuteDb) == 0);
    CHECK(std::fabs(volume_db(100) - 0.0f) < 0.001f);
    CHECK(std::fabs(volume_db(50) + 15.0f) < 0.001f);
    CHECK(std::fabs(volume_db(0) + 30.0f) < 0.001f);
    CHECK(volume_percent(volume_db(37)) == 37);
}

TEST(airplay_ntp_time)
{
    CHECK(ntp_us(uint64_t{5} << 32) == 5000000);
    CHECK(ntp_us((uint64_t{5} << 32) | 0x80000000u) == 5500000);
    CHECK(ntp_us(us_ntp(123456789)) == 123456789 - 1 || ntp_us(us_ntp(123456789)) == 123456789);
}

TEST(airplay_sender_clock_takes_the_short_round_trip)
{
    SenderClock clock;
    CHECK(!clock.synced());
    // the sender's clock is 1000 s ahead of ours; replies with 4 ms and 30 ms round trips
    const int64_t ahead = 1000000000;
    auto reply = [&](int64_t sent, int64_t round_trip, int64_t skew) {
        // the reply's half way is the sender's time: the late part of a slow one is on the way back
        const int64_t remote = sent + ahead + 2000 + skew;
        clock.add(sent, sent + round_trip, us_ntp(remote), us_ntp(remote));
    };
    reply(10000000, 4000, 0);
    REQUIRE(clock.synced());
    CHECK(std::llabs(clock.local_us(us_ntp(ahead + 20000000)) - 20000000) <= 2);
    // a slow reply (it waited 26 ms on its way back) does not move the clock
    reply(11000000, 30000, 0);
    CHECK(std::llabs(clock.local_us(us_ntp(ahead + 20000000)) - 20000000) <= 2);
    CHECK(clock.round_trip_us() == 4000);
    // a newer quick one does: the sender's clock fell 300 µs behind, and half of the 500 µs its
    // round trip took longer counts as the way there
    reply(12000000, 4500, -300);
    CHECK(std::llabs(clock.local_us(us_ntp(ahead + 20000000)) - 20000000 - (300 + 250)) <= 2);
    CHECK(clock.round_trip_us() == 4500);
    clock.reset();
    CHECK(!clock.synced());
}

TEST(airplay_sync_anchor_and_play_time)
{
    uint32_t latency = 0;
    // iTunes: rtp now 100000, less its latency of 77175 frames (88200 with the 11025 added)
    const Anchor anchor = sync_anchor(100000 - 77175, 100000, us_ntp(50000000), 44100, latency);
    CHECK(anchor.valid);
    CHECK(latency == 88200);
    CHECK(anchor.rtp == 100000 - 88200);
    SenderClock clock;
    clock.add(0, 0, us_ntp(0), us_ntp(0));
    // the anchor's frame plays at the packet's time, the next second's 44100 frames later
    CHECK(play_us(anchor, clock, anchor.rtp, 44100) == 50000000);
    CHECK(play_us(anchor, clock, anchor.rtp + 44100, 44100) == 51000000);
    CHECK(play_us(anchor, clock, anchor.rtp - 441, 44100) == 49990000);
    // RTP time wraps
    const Anchor wrapped = sync_anchor(0xfffffff0u - 77175, 0xfffffff0u, us_ntp(50000000), 44100, latency);
    CHECK(play_us(wrapped, clock, wrapped.rtp + 44100, 44100) == 51000000);
    // too little or too much latency is held within 11025 and 2.4 s
    sync_anchor(1000, 1000, 0, 44100, latency);
    CHECK(latency == kAddedLatency);
    sync_anchor(0, 500000, 0, 44100, latency);
    CHECK(latency == 105840);
}

TEST(airplay_playout_correction)
{
    CHECK(correct(0, 44100).step == Step::Write && correct(0, 44100).frames == 0);
    CHECK(correct(400, 44100).frames == 0);
    // a little late: a frame less; a little early: one more
    CHECK(correct(2000, 44100).step == Step::Write && correct(2000, 44100).frames == -1);
    CHECK(correct(-2000, 44100).step == Step::Write && correct(-2000, 44100).frames == 1);
    // far off: made up at once
    const Correction late = correct(100000, 44100);
    CHECK(late.step == Step::Skip && late.frames == 4410);
    const Correction early = correct(-1000000, 44100);
    CHECK(early.step == Step::Silence && early.frames == 44100);
}
