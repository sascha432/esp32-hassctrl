#pragma once

// The stream another component keeps in step with a clock (audio::sync_start, CONFIG_HC_AUDIO_SYNC):
// a queue of 16 bit mono samples between that component's task, which writes, and the audio task,
// which reads them as the music. The queue is short (kQueueFrames): the writer keeps the stream in
// step by what it writes when, so what waits here only adds delay.

#include "sdkconfig.h"

#if CONFIG_HC_AUDIO_SYNC

#include <cstddef>
#include <cstdint>

#include "source.hpp"

namespace hc::audio::detail {

class SyncSource final : public Source {
public:
    // About 85 ms at 48 kHz: enough for the writer's task to be late a little, the rest of a
    // chunk waits with the writer.
    static constexpr size_t kQueueFrames = 4096;

    // the queue in PSRAM where there is one, once (audio::start); false without memory
    static bool create();

    // the writer's side, one task (audio::sync_write)
    static size_t write(const int16_t *samples, size_t count, uint32_t rate, uint32_t timeout_ms);
    // any task: the frames waiting, and their rate
    static size_t queued(uint32_t &rate);

    // the audio task's side. read() always fills `max`: silence where the writer had nothing, so
    // the DMA never runs dry under the stream and the time the frames leave it stays known.
    size_t read(int16_t *out, size_t max) override;
    uint32_t sample_rate() const override;
    bool restart() override
    {
        return false;
    }
    // the stream's frames in the last read(), the rest of it was silence
    size_t last_frames() const
    {
        return last_frames_;
    }
    // drops up to `count` queued frames (they would have played under a sound): the number dropped
    size_t skip(size_t count);
    // drops everything queued (the stream ended)
    void clear();

private:
    size_t last_frames_ = 0;
};

} // namespace hc::audio::detail

#endif
