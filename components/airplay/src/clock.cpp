#include "clock.hpp"

#include <algorithm>

namespace hc::airplay::detail {

int64_t ntp_us(uint64_t ntp)
{
    const int64_t seconds = static_cast<int64_t>(ntp >> 32);
    const int64_t fraction = static_cast<int64_t>(((ntp & 0xffffffffu) * 1000000u) >> 32);
    return seconds * 1000000 + fraction;
}

uint64_t us_ntp(int64_t us)
{
    const uint64_t seconds = static_cast<uint64_t>(us / 1000000);
    const uint64_t rest = static_cast<uint64_t>(us % 1000000);
    return (seconds << 32) | ((rest << 32) / 1000000u);
}

void SenderClock::add(int64_t sent_us, int64_t received_us, uint64_t remote_rx, uint64_t remote_tx)
{
    const int64_t remote_in = ntp_us(remote_rx);
    const int64_t remote_out = ntp_us(remote_tx);
    // the sender's time spent on the request does not count
    const int64_t round_trip = std::max<int64_t>((received_us - sent_us) - std::max<int64_t>(remote_out - remote_in, 0), 0);
    const int64_t local_mid = sent_us + (received_us - sent_us) / 2;
    const int64_t remote_mid = remote_in + (remote_out - remote_in) / 2;
    samples_[next_] = {.round_trip = round_trip, .offset = local_mid - remote_mid};
    next_ = (next_ + 1) % kSamples;
    count_ = std::min(count_ + 1, kSamples);

    int64_t shortest = INT64_MAX;
    for (size_t i = 0; i < count_; i++) {
        shortest = std::min(shortest, samples_[i].round_trip);
    }
    // the newest one within the slack (the newest has the least drift)
    for (size_t back = 1; back <= count_; back++) {
        const Sample &sample = samples_[(next_ + kSamples - back) % kSamples];
        if (sample.round_trip <= shortest + kSlackUs) {
            offset_ = sample.offset;
            round_trip_ = sample.round_trip;
            return;
        }
    }
}

int64_t SenderClock::local_us(uint64_t remote_ntp) const
{
    return ntp_us(remote_ntp) + offset_;
}

void SenderClock::reset()
{
    count_ = 0;
    next_ = 0;
    offset_ = 0;
    round_trip_ = 0;
}

Anchor sync_anchor(uint32_t rtp_now_less_latency, uint32_t rtp_now, uint64_t ntp, uint32_t rate, uint32_t &latency)
{
    const uint32_t most = rate * 24 / 10;
    latency = std::clamp<uint32_t>(rtp_now - rtp_now_less_latency + kAddedLatency, kAddedLatency, most);
    return {.rtp = rtp_now - latency, .ntp = ntp, .valid = true};
}

int64_t frames_of(int64_t us, uint32_t rate)
{
    return rate == 0 ? 0 : us * static_cast<int64_t>(rate) / 1000000;
}

int64_t us_of(int64_t frames, uint32_t rate)
{
    return rate == 0 ? 0 : frames * 1000000 / static_cast<int64_t>(rate);
}

int64_t play_us(const Anchor &anchor, const SenderClock &clock, uint32_t rtp, uint32_t rate)
{
    const int32_t frames = static_cast<int32_t>(rtp - anchor.rtp);
    return clock.local_us(anchor.ntp) + us_of(frames, rate);
}

Correction correct(int64_t error_us, uint32_t rate)
{
    if (error_us > kHardUs) {
        return {.step = Step::Skip, .frames = static_cast<int32_t>(frames_of(error_us, rate))};
    }
    if (error_us < -kHardUs) {
        return {.step = Step::Silence, .frames = static_cast<int32_t>(frames_of(-error_us, rate))};
    }
    if (error_us > kFineUs) {
        return {.step = Step::Write, .frames = -1};
    }
    if (error_us < -kFineUs) {
        return {.step = Step::Write, .frames = 1};
    }
    return {};
}

} // namespace hc::airplay::detail
