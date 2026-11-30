#pragma once

// The sender's clock and its RTP time against the device's (esp_timer, µs), from RAOP's timing
// exchange and its sync packets, and the playout's correction. Pure, tested on the PC
// (host/tests/airplay_test.cpp).

#include <cstddef>
#include <cstdint>

namespace hc::airplay::detail {

// NTP time (seconds since 1900 in the high 32 bits, their fraction in the low 32) as µs, and back
int64_t ntp_us(uint64_t ntp);
uint64_t us_ntp(int64_t us);

// The sender's clock against ours: each reply of the timing exchange gives its time at the moment
// it took our request and sent the answer. The newest reply whose round trip is within 2 ms of
// the shortest of the last kSamples counts: a reply that waited in a queue on the way is off by
// half its wait.
class SenderClock {
public:
    static constexpr size_t kSamples = 8;
    static constexpr int64_t kSlackUs = 2000;

    // sent_us, received_us: our times of the request and the reply; remote_rx, remote_tx: the
    // sender's NTP times it took the request and sent the reply
    void add(int64_t sent_us, int64_t received_us, uint64_t remote_rx, uint64_t remote_tx);
    bool synced() const
    {
        return count_ > 0;
    }
    // the answers it has (at most kSamples)
    size_t samples() const
    {
        return count_;
    }
    // our time at the sender's NTP time
    int64_t local_us(uint64_t remote_ntp) const;
    // the round trip of the reply in use
    int64_t round_trip_us() const
    {
        return round_trip_;
    }
    void reset();

private:
    struct Sample {
        int64_t round_trip;
        // ours less the sender's, µs
        int64_t offset;
    };
    Sample samples_[kSamples] = {};
    size_t count_ = 0;
    size_t next_ = 0;
    int64_t offset_ = 0;
    int64_t round_trip_ = 0;
};

// What a sync packet says: the frame `rtp` plays at the sender's NTP time `ntp`.
struct Anchor {
    uint32_t rtp = 0;
    uint64_t ntp = 0;
    bool valid = false;
};

// RAOP's latency: the frames between the RTP time "now" of a sync packet and the frame that plays
// at its time, plus the 11025 frames (250 ms) a receiver adds, within 11025 and 2.4 s.
constexpr uint32_t kAddedLatency = 11025;
Anchor sync_anchor(uint32_t rtp_now_less_latency, uint32_t rtp_now, uint64_t ntp, uint32_t rate, uint32_t &latency);

// our time the frame `rtp` plays (RTP times wrap: the difference to the anchor counts)
int64_t play_us(const Anchor &anchor, const SenderClock &clock, uint32_t rtp, uint32_t rate);

// The frames of `us` at `rate`, and back
int64_t frames_of(int64_t us, uint32_t rate);
int64_t us_of(int64_t frames, uint32_t rate);

// What the playout does next, from the error of the next frame it writes: when it would leave the
// DMA against when the sender wants it to (µs, late is positive).
enum class Step : uint8_t { Write, Silence, Skip };
struct Correction {
    Step step = Step::Write;
    // Silence, Skip: that many frames; Write: one frame less (-1), one more (+1) or none (0) in
    // the chunk
    int32_t frames = 0;
};
// beyond it the error is made up at once (silence, frames skipped); within it a frame per chunk
constexpr int64_t kHardUs = 20000;
// within it nothing is corrected (the error of the DMA's timing)
constexpr int64_t kFineUs = 500;
Correction correct(int64_t error_us, uint32_t rate);

} // namespace hc::airplay::detail
