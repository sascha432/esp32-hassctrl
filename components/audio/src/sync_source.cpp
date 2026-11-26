#include "sync_source.hpp"

#if CONFIG_HC_AUDIO_SYNC

#include <algorithm>
#include <atomic>
#include <cstring>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

namespace hc::audio::detail {

namespace {

// A FreeRTOS stream buffer: one writer and one reader without a lock, and a writer that waits for
// room wakes as soon as the reader took some. Reads and writes are whole samples, so the bytes in
// it and the room left stay even, as long as it holds an even number of bytes: a full queue takes
// what fits of a write, and an odd byte there shifts every sample after it (white noise).
StreamBufferHandle_t g_queue = nullptr;
// ...WithCaps() creates it from static storage, which keeps one byte back: one more for the room
// of kQueueFrames whole samples (the dynamic create adds that byte itself)
constexpr size_t kQueueBytes = SyncSource::kQueueFrames * sizeof(int16_t);
// the rate of the frames in the queue; a writer with a new one waits until the queue is empty
std::atomic<uint32_t> g_rate{48000};
// a writer that finds no room waits for this many frames of it (11 ms at 48 kHz), not for room
// for its whole chunk, which can be longer than the queue
constexpr size_t kWaitFrames = 512;

} // namespace

bool SyncSource::create()
{
    if (g_queue == nullptr) {
        g_queue = xStreamBufferCreateWithCaps(kQueueBytes + 1, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (g_queue == nullptr) {
            g_queue = xStreamBufferCreateWithCaps(kQueueBytes + 1, sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        }
        // whole samples only (above): a FreeRTOS that counts the room otherwise gets no stream
        if (g_queue != nullptr && xStreamBufferSpacesAvailable(g_queue) != kQueueBytes) {
            vStreamBufferDeleteWithCaps(g_queue);
            g_queue = nullptr;
        }
    }
    return g_queue != nullptr;
}

size_t SyncSource::write(const int16_t *samples, size_t count, uint32_t rate, uint32_t timeout_ms)
{
    if (g_queue == nullptr || samples == nullptr || count == 0 || rate == 0) {
        return 0;
    }
    const TickType_t start = xTaskGetTickCount();
    const TickType_t limit = pdMS_TO_TICKS(timeout_ms);
    if (rate != g_rate.load()) {
        // the frames at the old rate play first, at the rate they were written at
        while (!xStreamBufferIsEmpty(g_queue)) {
            if (xTaskGetTickCount() - start >= limit) {
                return 0;
            }
            vTaskDelay(1);
        }
        g_rate.store(rate);
    }
    size_t sent = xStreamBufferSend(g_queue, samples, count * sizeof(int16_t), 0);
    if (sent == 0) {
        const TickType_t spent = xTaskGetTickCount() - start;
        const size_t want = std::min(count, kWaitFrames);
        sent = xStreamBufferSend(g_queue, samples, want * sizeof(int16_t), spent < limit ? limit - spent : 0);
    }
    return sent / sizeof(int16_t);
}

size_t SyncSource::queued(uint32_t &rate)
{
    rate = g_rate.load();
    return g_queue != nullptr ? xStreamBufferBytesAvailable(g_queue) / sizeof(int16_t) : 0;
}

size_t SyncSource::read(int16_t *out, size_t max)
{
    const size_t got = g_queue != nullptr ? xStreamBufferReceive(g_queue, out, max * sizeof(int16_t), 0) / sizeof(int16_t) : 0;
    if (got < max) {
        std::memset(out + got, 0, (max - got) * sizeof(int16_t));
    }
    last_frames_ = got;
    return max;
}

uint32_t SyncSource::sample_rate() const
{
    return g_rate.load();
}

size_t SyncSource::skip(size_t count)
{
    int16_t scratch[128];
    size_t dropped = 0;
    while (g_queue != nullptr && dropped < count) {
        const size_t want = std::min(count - dropped, std::size(scratch));
        const size_t got = xStreamBufferReceive(g_queue, scratch, want * sizeof(int16_t), 0) / sizeof(int16_t);
        if (got == 0) {
            break;
        }
        dropped += got;
    }
    return dropped;
}

void SyncSource::clear()
{
    skip(kQueueFrames);
    last_frames_ = 0;
}

} // namespace hc::audio::detail

#endif
