// components/audio/src/dma_timing.hpp: when the samples of a write to the I2S DMA leave it, for the
// Sendspin stream's played-frame reports.

#include "check.hpp"
#include "dma_timing.hpp"

using hc::audio::detail::dma_finish_us;
using hc::audio::detail::dma_ring_us;
using hc::audio::detail::frames_during;

// 8 buffers of 128 frames at 48 kHz: 21333 µs
constexpr int64_t kRing = dma_ring_us(8, 128, 48000);

TEST(dma_ring_is_every_buffer)
{
    CHECK(kRing == 21333);
    CHECK(dma_ring_us(8, 128, 16000) == 64000);
    CHECK(dma_ring_us(8, 128, 0) == 0);
}

TEST(dma_write_that_waited_ends_one_ring_after_the_send)
{
    // the write began at 1000, the driver sent a buffer at 1500, the task ran again at 1900
    CHECK(dma_finish_us(1000, 1900, 1500, kRing) == 1500 + kRing);
    // the send at the very start of the write still counts
    CHECK(dma_finish_us(1000, 1900, 1000, kRing) == 1000 + kRing);
}

TEST(dma_write_that_did_not_wait_ends_about_one_ring_after_it)
{
    // the last send was before the write: a free buffer was there
    CHECK(dma_finish_us(1000, 1010, 400, kRing) == 1010 + kRing);
    // a send "after" the write's end (the low 32 bits are from a later read): not this write's
    CHECK(dma_finish_us(1000, 1010, 1020, kRing) == 1010 + kRing);
}

TEST(dma_send_time_wraps_with_its_low_32_bits)
{
    // 71 minutes in: the write spans the wrap of the low 32 bits
    const int64_t wrap = int64_t{1} << 32;
    const int64_t before = wrap - 300;
    const int64_t after = wrap + 200;
    const auto sent_low = static_cast<uint32_t>(wrap - 100);
    CHECK(dma_finish_us(before, after, sent_low, kRing) == wrap - 100 + kRing);
    const auto sent_after_wrap = static_cast<uint32_t>(wrap + 50);
    CHECK(dma_finish_us(before, after, sent_after_wrap, kRing) == wrap + 50 + kRing);
}

TEST(frames_under_a_sound_follow_both_rates)
{
    uint32_t rest = 0;
    // 128 samples at 16 kHz last as long as 384 frames at 48 kHz
    CHECK(frames_during(128, 16000, 48000, rest) == 384 && rest == 0);
    // at 22.05 kHz the division leaves a remainder, carried to the next chunk
    uint32_t total = 0;
    for (int i = 0; i < 22050 / 128; i++) {
        total += frames_during(128, 22050, 48000, rest);
    }
    total += frames_during(22050 % 128, 22050, 48000, rest);
    // one second of the sound: exactly one second of the stream
    CHECK(total == 48000 && rest == 0);
    CHECK(frames_during(128, 0, 48000, rest) == 0);
}
