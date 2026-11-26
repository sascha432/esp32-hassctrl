#pragma once

// When samples written to the I2S DMA will have left it (the synced stream, CONFIG_HC_AUDIO_SYNC).
// Pure arithmetic, no ESP-IDF: built by the host tests too (host/tests/dma_timing_test.cpp).
//
// The driver (esp_driver_i2s, i2s_channel_write) fills one DMA buffer at a time and takes the next
// one from its queue of sent buffers, waiting while there is none. The DMA sends its buffers in a
// ring, so a buffer taken right after the DMA sent it plays again after all the others: its last
// sample leaves the DMA one ring (`ring_us`, every buffer's duration) after that send. The send's
// time comes from the driver's on_sent interrupt, which is exact; the write's own wake-up is not,
// another task may run first.

#include <cstdint>

namespace hc::audio::detail {

// `before`, `after`: the clock (µs) around a write of exactly one DMA buffer; `sent_low`: the low 32
// bits of the time of the last on_sent; `ring_us`: the duration of all DMA buffers. A write that
// waited for a buffer has that send between `before` and `after`: the buffer it filled ends one ring
// after it. A write that found a buffer free (the first ones after the channel started, before the
// ring was full) ends about one ring after `after`; the library corrects that guess with the next
// write that waits.
inline int64_t dma_finish_us(int64_t before, int64_t after, uint32_t sent_low, int64_t ring_us)
{
    // the low 32 bits wrap every 71 minutes; the difference to `after` stays right across that
    const auto since_sent = static_cast<int32_t>(static_cast<uint32_t>(after) - sent_low);
    const int64_t sent = after - since_sent;
    if (since_sent >= 0 && sent >= before) {
        return sent + ring_us;
    }
    return after + ring_us;
}

// the duration of `buffers` DMA buffers of `frames` frames at `rate`
constexpr int64_t dma_ring_us(uint32_t buffers, uint32_t frames, uint32_t rate)
{
    return rate == 0 ? 0 : static_cast<int64_t>(buffers) * frames * 1000000 / rate;
}

// Frames of a stream at `stream_rate` that last as long as `count` samples at `sound_rate`, with
// the remainder of the division carried in `rest` (the stream's frames dropped under a sound, which
// plays at its own rate).
inline uint32_t frames_during(uint32_t count, uint32_t sound_rate, uint32_t stream_rate, uint32_t &rest)
{
    if (sound_rate == 0) {
        return 0;
    }
    const uint64_t total = static_cast<uint64_t>(count) * stream_rate + rest;
    rest = static_cast<uint32_t>(total % sound_rate);
    return static_cast<uint32_t>(total / sound_rate);
}

} // namespace hc::audio::detail
