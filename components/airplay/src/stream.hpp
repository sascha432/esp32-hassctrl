#pragma once

// A session's audio (RAOP over UDP): the three sockets (audio, control, timing), the packets
// decrypted, decoded and mixed to mono into a ring by their sequence number, lost ones asked for
// again, the sender's clock from the timing exchange and its sync packets, and the playout into
// components/audio (audio::sync_*) at the time the sender gives. One session at a time: its own
// task while it lasts, every function here called from the component's task.

#include <cstddef>
#include <cstdint>

#include "protocol.hpp"

namespace hc::airplay::detail::stream {

struct Config {
    // the sender: its address (network order) and the ports of SETUP's Transport
    uint32_t sender_ip = 0;
    uint16_t control_port = 0;
    uint16_t timing_port = 0;
    // codec, its settings and the rate (ANNOUNCE)
    Announce announce;
    bool encrypted = false;
    uint8_t key[16] = {};
    uint8_t iv[16] = {};
};

// our ports for SETUP's answer
struct Ports {
    uint16_t audio = 0;
    uint16_t control = 0;
    uint16_t timing = 0;
};

struct Stats {
    // its audio is the music now (audio::sync_start, not paused, not replaced)
    bool playing = false;
    // the stream had to give way to other music (audio::SyncReplaced) and waits for the sender's
    // next start (RECORD, FLUSH)
    bool replaced = false;
    // no packet came for a while: the sender stopped without saying so
    bool idle = false;
    bool clock_synced = false;
    uint32_t round_trip_us = 0;
    uint32_t latency_frames = 0;
    int32_t error_us = 0;
    uint32_t packets = 0;
    uint32_t resends = 0;
    uint32_t recovered = 0;
    uint32_t lost = 0;
    uint32_t late = 0;
    uint32_t played_frames = 0;
    // the RTP time that plays now (progress), valid while playing
    uint32_t rtp_now = 0;
    size_t stack_unused = 0;
};

// The ring, the decoder, the sockets and the task: false when one of them is missing (then all
// of them go again).
bool open(const Config &config, Ports &ports);
bool is_open();
// RECORD: the packets from `seq` on play
void record(uint16_t seq, uint32_t rtp);
// FLUSH: what is buffered goes and the packets before `seq` are dropped (the sender paused or
// seeks); the audio's stream ends until the next packets come
void flush(uint16_t seq, uint32_t rtp);
// the sender's mute
void set_muted(bool muted);
// The task ends and everything goes; the audio's stream ends with it.
void close();
Stats stats();

} // namespace hc::airplay::detail::stream
