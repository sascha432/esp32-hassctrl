#include "stream.hpp"

// Ported from squeezelite-esp32's components/raop/rtp.c (MIT; James Laird's HairTunes, modular
// by philippe44): the packet types, the ring by sequence number, the requests for lost packets,
// the timing exchange and the sync packets' latency. The playout is this project's: it writes into
// components/audio's synced stream and steers by its reports of when frames leave the DMA.

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <new>

#include "clock.hpp"
#include "crypto.hpp"
#include "esp_alac_dec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hc/audio/audio.hpp"
#include "lwip/sockets.h"

namespace hc::airplay::detail::stream {

namespace {

constexpr const char *kTag = "airplay";

// The task: the sockets, the decoder, the playout. Its stack in PSRAM: it writes no flash and the
// JC3248W535's internal RAM is short. As high as the audio task (5), above LVGL (4): the audio
// queue it fills holds 46 ms (kQueueFrames) and a packet burst must not wait for a redraw.
constexpr uint32_t kStackSize = 4096;
constexpr UBaseType_t kPriority = 5;
// how long the task waits for a packet before it looks after the playout again
constexpr int kSelectUs = 4000;

// an RTP packet of RAOP: 12 bytes of header, 352 frames of ALAC or PCM (1408 bytes at most)
constexpr size_t kMaxPacket = 2048;
// the ring holds this much of the stream (the sender sends about 2 s ahead), as a power of two of
// packets so the sequence numbers' wrap falls on a slot boundary
constexpr uint32_t kRingMs = 4000;
constexpr uint16_t kMinSlots = 64;
constexpr uint16_t kMaxSlots = 1024;

// The audio's stream starts when the first frame is due within this, with silence until the audio
// task reported a whole DMA ring and a little more: only a write that waited for the DMA tells
// when it plays (dma_timing.hpp), and after a pause the ring starts nearly empty. Then exactly the
// silence that is still missing.
constexpr int64_t kStartLeadUs = 150000;
// the audio queue is filled up to this many frames (it holds 4096): the lead the playout keeps
constexpr size_t kQueueFrames = 2048;
// components/audio's DMA ring (8 buffers of 128 frames): what plays before the queue's frames
constexpr int64_t kDmaFrames = 8 * 128;

// The timing exchange: one request every 250 ms until the clock has its samples, then one every
// 2 s. The audio starts only after kClockSamples answers: an early answer that waited somewhere
// (51 ms where the later ones took 5) moves the clock by half of that when a quick one replaces
// it, and the playout would then have that much to make up while it plays.
constexpr int64_t kTimingFastUs = 250000;
constexpr int64_t kTimingEveryUs = 2000000;
constexpr size_t kClockSamples = 3;
// a lost packet is asked for again after this, at most kMaxAsks times
constexpr int64_t kAskAgainUs = 250000;
constexpr uint8_t kMaxAsks = 4;
constexpr int64_t kScanEveryUs = 20000;
// no packet for this long while the ring is empty: the sender stopped (without FLUSH); the audio's
// stream ends until the next packets come
constexpr int64_t kIdleUs = 1500000;
constexpr int64_t kStatsEveryUs = 100000;

enum Socket : uint8_t { Audio, Control, Timing };

struct Slot {
    uint32_t rtp;
    // when it was last asked for again
    int64_t asked_us;
    uint16_t frames;
    uint8_t asks;
    bool ready;
    // a hole between packets that came: the sender is asked for it
    bool missing;
};

enum class CommandKind : uint8_t { Record, Flush };

struct Command {
    CommandKind kind;
    uint16_t seq;
    uint32_t rtp;
};

struct State {
    Config config;
    int sockets[3] = {-1, -1, -1};
    PacketCipher cipher;
    void *decoder = nullptr;
    uint32_t rate = 44100;
    uint8_t channels = 2;
    // frames of a packet
    uint32_t frames = 352;

    Slot *slots = nullptr;
    int16_t *pcm = nullptr;
    uint16_t slot_count = 0;
    uint8_t *packet = nullptr;
    uint8_t *plain = nullptr;
    int16_t *decoded = nullptr;

    // the ring: the next packet to play and the newest that came; `have`: one came since the start
    uint16_t read = 0;
    uint16_t write = 0;
    bool have = false;
    // the first sequence number that may come (RECORD, FLUSH), -1: any
    int32_t first = -1;
    // the frames of the read packet written already
    uint32_t offset = 0;

    SenderClock clock;
    // the timing exchange answered once: until then the sync packets set the clock
    bool timing_answered = false;
    Anchor anchor;
    uint32_t latency = 0;
    // the audio's stream is ours and on; replaced: other music took it, the sender's next start
    // (RECORD, FLUSH) is waited for
    bool started = false;
    // the first frame of the audio's stream is placed at its time (silence before it, frames of
    // it skipped); then the playout only corrects
    bool aligned = false;
    bool replaced = false;
    bool idle = false;
    // the frames handed to sync_write() since the audio's stream started
    uint32_t written = 0;
    int32_t error_us = 0;

    int64_t packet_us = 0;
    int64_t timing_us = 0;
    int64_t scan_us = 0;
    int64_t stats_us = 0;

    uint32_t packets = 0;
    uint32_t resends = 0;
    uint32_t recovered = 0;
    uint32_t lost = 0;
    uint32_t late = 0;
};

const int16_t kSilence[352] = {};

State *g_state = nullptr;
TaskHandle_t g_task = nullptr;
std::atomic<bool> g_running{false};
QueueHandle_t g_commands = nullptr;
SemaphoreHandle_t g_done = nullptr;

std::mutex g_stats_mutex;
Stats g_stats;

// The audio task's reports of our frames (audio::SyncPlayed): how many went to the DMA since the
// stream started and when the last of them will have left it.
std::mutex g_report_mutex;
uint32_t g_reported = 0;
int64_t g_finish_us = 0;
std::atomic<bool> g_replaced{false};

void on_played(uint32_t frames, int64_t finish_us)
{
    std::lock_guard lock(g_report_mutex);
    g_reported += frames;
    g_finish_us = finish_us;
}

void on_replaced()
{
    g_replaced.store(true);
}

audio::SyncOwner g_owner{.played = on_played, .replaced = on_replaced};

uint16_t get16(const uint8_t *p)
{
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t get32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

uint64_t get64(const uint8_t *p)
{
    return (static_cast<uint64_t>(get32(p)) << 32) | get32(p + 4);
}

void put16(uint8_t *p, uint16_t value)
{
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value);
}

void put64(uint8_t *p, uint64_t value)
{
    for (int i = 7; i >= 0; i--) {
        p[i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
}

// sequence numbers wrap: a comes before b
bool before(uint16_t a, uint16_t b)
{
    return static_cast<int16_t>(a - b) < 0;
}

Slot &slot_of(State &s, uint16_t seq)
{
    return s.slots[seq % s.slot_count];
}

int16_t *pcm_of(State &s, uint16_t seq)
{
    return s.pcm + static_cast<size_t>(seq % s.slot_count) * s.frames;
}

bool ring_empty(const State &s)
{
    return !s.have || before(s.write, s.read);
}

void send_to(State &s, Socket socket, uint16_t port, const uint8_t *data, size_t size)
{
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = s.config.sender_ip;
    to.sin_port = htons(port);
    sendto(s.sockets[socket], data, size, 0, reinterpret_cast<const sockaddr *>(&to), sizeof(to));
}

// The timing exchange: our time in the request's transmit field, which the reply gives back.
void send_timing(State &s, int64_t now)
{
    uint8_t request[32] = {0x80, 0xd2, 0x00, 0x07};
    put64(request + 24, us_ntp(now));
    send_to(s, Timing, s.config.timing_port, request, sizeof(request));
    s.timing_us = now;
}

void send_resend(State &s, uint16_t first, uint16_t count)
{
    uint8_t request[8] = {0x80, 0xd5, 0x00, 0x01};
    put16(request + 4, first);
    put16(request + 6, count);
    send_to(s, Control, s.config.control_port, request, sizeof(request));
    s.resends += count;
}

// a packet's audio as mono 16 bit into `mono`: the frames, 0 when it does not decode
uint32_t decode(State &s, const uint8_t *data, size_t size, int16_t *mono)
{
    const uint8_t *in = data;
    if (s.cipher.is_open()) {
        if (!s.cipher.decrypt(data, size, s.plain)) {
            return 0;
        }
        in = s.plain;
    }
    const size_t frame_bytes = static_cast<size_t>(s.channels) * 2;
    uint32_t frames = 0;
    if (s.config.announce.codec == Codec::Alac) {
        esp_audio_dec_in_raw_t raw{};
        raw.buffer = const_cast<uint8_t *>(in);
        raw.len = static_cast<uint32_t>(size);
        esp_audio_dec_out_frame_t out{};
        out.buffer = reinterpret_cast<uint8_t *>(s.decoded);
        out.len = static_cast<uint32_t>(s.frames * frame_bytes);
        esp_audio_dec_info_t info{};
        if (esp_alac_dec_decode(s.decoder, &raw, &out, &info) != ESP_AUDIO_ERR_OK) {
            return 0;
        }
        frames = std::min<uint32_t>(out.decoded_size / frame_bytes, s.frames);
    } else {
        // L16: big endian
        frames = std::min<uint32_t>(static_cast<uint32_t>(size / frame_bytes), s.frames);
        for (size_t i = 0; i < static_cast<size_t>(frames) * s.channels; i++) {
            s.decoded[i] = static_cast<int16_t>(get16(in + i * 2));
        }
    }
    for (uint32_t i = 0; i < frames; i++) {
        mono[i] = s.channels == 2 ? static_cast<int16_t>((s.decoded[i * 2] + s.decoded[i * 2 + 1]) / 2) : s.decoded[i];
    }
    return frames;
}

void reset_ring(State &s)
{
    for (uint16_t i = 0; i < s.slot_count; i++) {
        s.slots[i].ready = false;
        s.slots[i].missing = false;
    }
    s.have = false;
    s.offset = 0;
}

// the audio's stream ends (pause, flush, the sender went quiet); the ring stays
void stop_audio(State &s)
{
    if (s.started) {
        audio::sync_stop(g_owner);
        s.started = false;
    }
}

void put_packet(State &s, uint16_t seq, uint32_t rtp, const uint8_t *data, size_t size, bool resent)
{
    if (s.first >= 0 && before(seq, static_cast<uint16_t>(s.first))) {
        return;
    }
    if (!s.have) {
        s.read = seq;
        s.write = seq;
        s.offset = 0;
        s.have = true;
        s.first = -1;
        ESP_LOGI(kTag, "first packet %u", seq);
    } else if (before(s.write, seq)) {
        const uint16_t gap = static_cast<uint16_t>(seq - s.write - 1);
        if (gap >= s.slot_count / 2) {
            // a long silence of the network: what was there is of no use
            ESP_LOGW(kTag, "%u packets missing, the ring starts again at %u", gap, seq);
            reset_ring(s);
            s.read = seq;
            s.have = true;
        } else {
            for (uint16_t missing = static_cast<uint16_t>(s.write + 1); missing != seq; missing++) {
                Slot &hole = slot_of(s, missing);
                hole = {.rtp = rtp - static_cast<uint32_t>(static_cast<uint16_t>(seq - missing)) * s.frames,
                        .asked_us = 0,
                        .frames = static_cast<uint16_t>(s.frames),
                        .asks = 0,
                        .ready = false,
                        .missing = true};
            }
        }
        s.write = seq;
        // more than the ring holds: the oldest go
        if (static_cast<uint16_t>(s.write - s.read) >= s.slot_count) {
            s.read = static_cast<uint16_t>(s.write - s.slot_count + 1);
            s.offset = 0;
            s.lost++;
        }
    } else if (before(seq, s.read)) {
        s.late++;
        return;
    } else if (slot_of(s, seq).ready) {
        // a second copy
        return;
    } else if (resent) {
        s.recovered++;
    }
    Slot &slot = slot_of(s, seq);
    const uint32_t frames = decode(s, data, size, pcm_of(s, seq));
    slot.rtp = rtp;
    slot.frames = static_cast<uint16_t>(frames > 0 ? frames : s.frames);
    slot.ready = frames > 0;
    slot.missing = frames == 0;
    slot.asked_us = 0;
    slot.asks = 0;
}

void on_packet(State &s, Socket socket, const uint8_t *packet, size_t size, int64_t now)
{
    if (size < 4) {
        return;
    }
    const uint8_t type = packet[1] & 0x7f;
    if (type == 0x60 || type == 0x56) {
        // audio; a resent one has 4 more bytes in front
        const bool resent = type == 0x56;
        const uint8_t *rtp = resent ? packet + 4 : packet;
        const size_t length = resent ? size - 4 : size;
        if (length < 12 + 16) {
            return;
        }
        s.packets++;
        s.packet_us = now;
        if (s.idle) {
            s.idle = false;
        }
        put_packet(s, get16(rtp + 2), get32(rtp + 4), rtp + 12, length - 12, resent);
    } else if (type == 0x54 && socket == Control && size >= 20) {
        // sync: the frame "now less the latency" plays at the NTP time
        uint32_t latency = 0;
        const Anchor anchor = sync_anchor(get32(packet + 4), get32(packet + 16), get64(packet + 8), s.rate, latency);
        if (!s.anchor.valid || latency != s.latency) {
            ESP_LOGI(kTag, "sync: latency %lu frames", static_cast<unsigned long>(latency));
        }
        s.anchor = anchor;
        s.latency = latency;
        // A sender whose timing port does not answer (a firewall on a PC): the packet's time as
        // its time of arrival, off by the way through the network (about a millisecond here).
        if (!s.timing_answered) {
            const uint64_t ntp = get64(packet + 8);
            s.clock.add(now, now, ntp, ntp);
        }
    } else if (type == 0x53 && socket == Timing && size >= 32) {
        const int64_t sent = ntp_us(get64(packet + 8));
        if (sent > now || now - sent > 1000000) {
            return;
        }
        if (!s.timing_answered) {
            // only the exchange from now on
            s.clock.reset();
            s.timing_answered = true;
        }
        const bool synced = s.clock.synced();
        s.clock.add(sent, now, get64(packet + 16), get64(packet + 24));
        if (!synced) {
            ESP_LOGI(kTag, "clock: round trip %lld us", static_cast<long long>(s.clock.round_trip_us()));
        }
    }
}

void receive(State &s, Socket socket, int64_t now)
{
    for (int i = 0; i < 32; i++) {
        const ssize_t size = recv(s.sockets[socket], s.packet, kMaxPacket, MSG_DONTWAIT);
        if (size <= 0) {
            return;
        }
        on_packet(s, socket, s.packet, static_cast<size_t>(size), now);
    }
}

// the lost packets of the ring, asked for in runs
void ask_again(State &s, int64_t now)
{
    s.scan_us = now;
    if (ring_empty(s)) {
        return;
    }
    uint16_t first = 0;
    uint16_t count = 0;
    for (uint16_t seq = s.read; !before(s.write, seq); seq++) {
        Slot &slot = slot_of(s, seq);
        const bool want = slot.missing && !slot.ready && slot.asks < kMaxAsks &&
                          (slot.asks == 0 || now - slot.asked_us > kAskAgainUs);
        if (want) {
            if (count == 0) {
                first = seq;
            }
            count++;
            slot.asked_us = now;
            slot.asks++;
        } else if (count > 0) {
            send_resend(s, first, count);
            count = 0;
        }
        if (seq == s.write) {
            break;
        }
    }
    if (count > 0) {
        send_resend(s, first, count);
    }
}

// when the next frame handed to sync_write() starts to play: after the frames written and not yet
// reported, from the audio task's last report; never before what the DMA and the queue hold.
// `known`: the frames reported since the stream started.
int64_t predicted_us(const State &s, int64_t now, size_t queued, uint32_t &known)
{
    const int64_t floor = now + us_of(kDmaFrames + static_cast<int64_t>(queued), s.rate);
    uint32_t reported = 0;
    int64_t finish = 0;
    {
        std::lock_guard lock(g_report_mutex);
        reported = g_reported;
        finish = g_finish_us;
    }
    known = reported;
    if (reported == 0) {
        return floor;
    }
    return std::max(floor, finish + us_of(static_cast<int32_t>(s.written - reported), s.rate));
}

size_t write_audio(State &s, const int16_t *samples, size_t count)
{
    const size_t taken = audio::sync_write(g_owner, samples, count, s.rate, 0);
    s.written += static_cast<uint32_t>(taken);
    return taken;
}

// `count` frames of the ring are done (played or skipped)
void advance(State &s, uint32_t count)
{
    while (count > 0 && !ring_empty(s)) {
        Slot &slot = slot_of(s, s.read);
        const uint32_t rest = slot.frames - s.offset;
        if (count < rest) {
            s.offset += count;
            return;
        }
        count -= rest;
        slot.ready = false;
        slot.missing = false;
        s.offset = 0;
        s.read++;
    }
}

// The ring to the audio queue at the sender's time: the next frame's error (when it would play
// against when it should) decides whether it plays, a frame less or more, silence first or frames
// skipped.
void playout(State &s, int64_t now)
{
    // (a sender whose timing port does not answer: the sync packets' clock, see on_packet)
    const bool clock_ready = s.timing_answered ? s.clock.samples() >= kClockSamples : s.clock.synced();
    if (!s.anchor.valid || !clock_ready || s.replaced) {
        return;
    }
    for (int round = 0; round < 8 && !ring_empty(s); round++) {
        Slot &slot = slot_of(s, s.read);
        const uint32_t rtp = slot.rtp + s.offset;
        const int64_t target = play_us(s.anchor, s.clock, rtp, s.rate);
        if (!s.started) {
            if (target - now > kStartLeadUs) {
                return;
            }
            if (!audio::sync_start(g_owner)) {
                return;
            }
            {
                std::lock_guard lock(g_report_mutex);
                g_reported = 0;
                g_finish_us = 0;
            }
            s.written = 0;
            s.started = true;
            s.aligned = false;
            ESP_LOGI(kTag, "plays from %u", s.read);
        }
        uint32_t queue_rate = 0;
        const size_t queued = audio::sync_queued(queue_rate);
        if (queued >= kQueueFrames) {
            return;
        }
        const size_t room = kQueueFrames - queued;
        uint32_t known = 0;
        const int64_t error = predicted_us(s, now, queued, known) - target;
        s.error_us = static_cast<int32_t>(std::clamp<int64_t>(error, INT32_MIN, INT32_MAX));
        if (!s.aligned) {
            constexpr uint32_t kSteady = kDmaFrames + 256;
            if (known < kSteady) {
                // the lead, until the reports are those of a full DMA ring
                if (s.written < kSteady + 256) {
                    write_audio(s, kSilence, std::min<size_t>({kSteady + 256 - s.written, room, std::size(kSilence)}));
                }
                return;
            }
            const int64_t frames = frames_of(error < 0 ? -error : error, s.rate);
            if (error < -kFineUs && frames > 0) {
                const size_t count = std::min<size_t>({static_cast<size_t>(frames), room, std::size(kSilence)});
                if (write_audio(s, kSilence, count) == 0) {
                    return;
                }
                continue;
            }
            if (error > kFineUs && frames > 0) {
                s.late++;
                advance(s, static_cast<uint32_t>(frames));
                continue;
            }
            s.aligned = true;
        }
        const Correction correction = correct(error, s.rate);
        if (correction.step == Step::Skip) {
            s.late++;
            advance(s, static_cast<uint32_t>(correction.frames));
            continue;
        }
        if (correction.step == Step::Silence) {
            const size_t count = std::min<size_t>({static_cast<size_t>(correction.frames), room, std::size(kSilence)});
            if (write_audio(s, kSilence, count) == 0) {
                return;
            }
            continue;
        }
        // the rest of the packet, a frame less or one more
        const uint32_t rest = slot.frames - s.offset;
        const size_t count = std::min<size_t>(rest, room);
        const int16_t *samples = slot.ready ? pcm_of(s, s.read) + s.offset : kSilence;
        if (!slot.ready && s.offset == 0) {
            s.lost++;
        }
        const size_t give = correction.frames < 0 && count > 1 ? count - 1 : count;
        const size_t taken = write_audio(s, samples, give);
        if (taken == 0) {
            return;
        }
        if (taken < give) {
            advance(s, static_cast<uint32_t>(taken));
            return;
        }
        if (correction.frames > 0) {
            write_audio(s, samples + taken - 1, 1);
        }
        advance(s, static_cast<uint32_t>(count));
    }
}

void handle(State &s, const Command &command)
{
    reset_ring(s);
    stop_audio(s);
    s.replaced = false;
    s.idle = false;
    if (command.kind == CommandKind::Record) {
        s.first = (command.seq != 0 || command.rtp != 0) ? command.seq : -1;
        ESP_LOGI(kTag, "record from %u", command.seq);
    } else {
        s.first = command.seq;
        ESP_LOGI(kTag, "flush before %u", command.seq);
    }
}

void publish(State &s, int64_t now)
{
    s.stats_us = now;
    uint32_t reported = 0;
    {
        std::lock_guard lock(g_report_mutex);
        reported = g_reported;
    }
    std::lock_guard lock(g_stats_mutex);
    g_stats.playing = s.started && !s.replaced;
    g_stats.replaced = s.replaced;
    g_stats.idle = s.idle;
    g_stats.clock_synced = s.clock.synced();
    g_stats.round_trip_us = static_cast<uint32_t>(s.clock.round_trip_us());
    g_stats.latency_frames = s.latency;
    g_stats.error_us = s.error_us;
    g_stats.packets = s.packets;
    g_stats.resends = s.resends;
    g_stats.recovered = s.recovered;
    g_stats.lost = s.lost;
    g_stats.late = s.late;
    g_stats.played_frames = reported;
    g_stats.rtp_now = s.anchor.valid && s.clock.synced()
                          ? s.anchor.rtp + static_cast<uint32_t>(frames_of(now - s.clock.local_us(s.anchor.ntp), s.rate))
                          : 0;
    g_stats.stack_unused = uxTaskGetStackHighWaterMark(nullptr);
}

void task(void *)
{
    State &s = *g_state;
    const int64_t start = esp_timer_get_time();
    send_timing(s, start);
    const int top = std::max({s.sockets[Audio], s.sockets[Control], s.sockets[Timing]});
    while (g_running.load()) {
        Command command;
        while (xQueueReceive(g_commands, &command, 0) == pdTRUE) {
            handle(s, command);
        }
        if (g_replaced.exchange(false) && s.started) {
            // other music took the audio's stream: no sync_stop (it is not ours), no new start
            // until the sender starts again
            s.started = false;
            s.replaced = true;
            ESP_LOGI(kTag, "replaced by other music");
        }
        fd_set readable;
        FD_ZERO(&readable);
        for (const int socket : s.sockets) {
            FD_SET(socket, &readable);
        }
        timeval timeout{.tv_sec = 0, .tv_usec = kSelectUs};
        const int ready = select(top + 1, &readable, nullptr, nullptr, &timeout);
        const int64_t now = esp_timer_get_time();
        if (ready > 0) {
            for (uint8_t socket = Audio; socket <= Timing; socket++) {
                if (FD_ISSET(s.sockets[socket], &readable)) {
                    receive(s, static_cast<Socket>(socket), now);
                }
            }
        }
        const bool settled = s.timing_answered && s.clock.samples() >= SenderClock::kSamples;
        if (now - s.timing_us > (settled ? kTimingEveryUs : kTimingFastUs)) {
            send_timing(s, now);
        }
        if (now - s.scan_us > kScanEveryUs) {
            ask_again(s, now);
        }
        playout(s, now);
        if (s.started && ring_empty(s) && now - s.packet_us > kIdleUs) {
            ESP_LOGI(kTag, "no packets: the stream waits");
            stop_audio(s);
            s.idle = true;
        }
        if (now - s.stats_us > kStatsEveryUs) {
            publish(s, now);
        }
    }
    stop_audio(s);
    xSemaphoreGive(g_done);
    // close() deletes it (a task with its stack from heap_caps cannot delete itself)
    vTaskSuspend(nullptr);
}

// a UDP socket on a port lwIP picks, without blocking
int open_socket(uint16_t &port)
{
    const int socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket < 0) {
        return -1;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = 0;
    socklen_t length = sizeof(address);
    if (bind(socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0 ||
        getsockname(socket, reinterpret_cast<sockaddr *>(&address), &length) != 0) {
        ::close(socket);
        return -1;
    }
    port = ntohs(address.sin_port);
    return socket;
}

void free_state()
{
    State *s = g_state;
    if (s == nullptr) {
        return;
    }
    for (int &socket : s->sockets) {
        if (socket >= 0) {
            ::close(socket);
            socket = -1;
        }
    }
    if (s->decoder != nullptr) {
        esp_alac_dec_close(s->decoder);
    }
    heap_caps_free(s->slots);
    heap_caps_free(s->pcm);
    heap_caps_free(s->packet);
    heap_caps_free(s->plain);
    heap_caps_free(s->decoded);
    s->~State();
    heap_caps_free(s);
    g_state = nullptr;
}

void *allocate(size_t size)
{
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

} // namespace

bool open(const Config &config, Ports &ports)
{
    close();
    if (g_commands == nullptr) {
        g_commands = xQueueCreate(4, sizeof(Command));
        g_done = xSemaphoreCreateBinary();
        if (g_commands == nullptr || g_done == nullptr) {
            return false;
        }
    }
    void *memory = allocate(sizeof(State));
    if (memory == nullptr) {
        return false;
    }
    g_state = new (memory) State();
    State &s = *g_state;
    s.config = config;
    s.rate = config.announce.rate;
    s.channels = config.announce.channels;
    s.frames = config.announce.frames_per_packet();
    const uint32_t wanted = kRingMs * s.rate / 1000 / s.frames + 1;
    s.slot_count = kMinSlots;
    while (s.slot_count < wanted && s.slot_count < kMaxSlots) {
        s.slot_count = static_cast<uint16_t>(s.slot_count * 2);
    }
    s.slots = static_cast<Slot *>(allocate(sizeof(Slot) * s.slot_count));
    s.pcm = static_cast<int16_t *>(allocate(sizeof(int16_t) * s.slot_count * s.frames));
    s.packet = static_cast<uint8_t *>(allocate(kMaxPacket));
    s.plain = static_cast<uint8_t *>(allocate(kMaxPacket));
    s.decoded = static_cast<int16_t *>(allocate(sizeof(int16_t) * s.frames * s.channels));
    bool ok = s.slots != nullptr && s.pcm != nullptr && s.packet != nullptr && s.plain != nullptr && s.decoded != nullptr;
    if (ok && config.announce.codec == Codec::Alac) {
        uint8_t cookie[24];
        alac_cookie(config.announce, cookie);
        esp_alac_dec_cfg_t alac{.codec_spec_info = cookie, .spec_info_len = sizeof(cookie)};
        ok = esp_alac_dec_open(&alac, sizeof(alac), &s.decoder) == ESP_AUDIO_ERR_OK;
        if (!ok) {
            ESP_LOGE(kTag, "ALAC decoder");
        }
    }
    if (ok && config.encrypted) {
        ok = s.cipher.open(config.key, config.iv);
        if (!ok) {
            ESP_LOGE(kTag, "AES key");
        }
    }
    uint16_t *local[3] = {&ports.audio, &ports.control, &ports.timing};
    for (int i = 0; ok && i < 3; i++) {
        s.sockets[i] = open_socket(*local[i]);
        ok = s.sockets[i] >= 0;
    }
    if (ok) {
        xQueueReset(g_commands);
        xSemaphoreTake(g_done, 0);
        g_replaced.store(false);
        g_running.store(true);
        ok = xTaskCreateWithCaps(task, "airplay_rtp", kStackSize, nullptr, kPriority, &g_task,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
        if (!ok) {
            g_task = nullptr;
            g_running.store(false);
        }
    }
    if (!ok) {
        ESP_LOGE(kTag, "no stream: out of memory or sockets");
        free_state();
        return false;
    }
    {
        std::lock_guard lock(g_stats_mutex);
        g_stats = Stats{};
    }
    ESP_LOGI(kTag, "stream: %s %lu Hz, %u ch, %lu frames a packet, %u packets in the ring",
             config.announce.codec == Codec::Alac ? "ALAC" : "PCM", static_cast<unsigned long>(s.rate), s.channels,
             static_cast<unsigned long>(s.frames), s.slot_count);
    return true;
}

bool is_open()
{
    return g_task != nullptr;
}

void record(uint16_t seq, uint32_t rtp)
{
    if (g_task != nullptr) {
        const Command command{.kind = CommandKind::Record, .seq = seq, .rtp = rtp};
        xQueueSend(g_commands, &command, pdMS_TO_TICKS(100));
    }
}

void flush(uint16_t seq, uint32_t rtp)
{
    if (g_task != nullptr) {
        const Command command{.kind = CommandKind::Flush, .seq = seq, .rtp = rtp};
        xQueueSend(g_commands, &command, pdMS_TO_TICKS(100));
    }
}

void set_muted(bool muted)
{
    audio::sync_set_muted(g_owner, muted);
}

void close()
{
    if (g_task != nullptr) {
        g_running.store(false);
        xSemaphoreTake(g_done, portMAX_DELAY);
        vTaskDeleteWithCaps(g_task);
        g_task = nullptr;
    }
    free_state();
    std::lock_guard lock(g_stats_mutex);
    g_stats = Stats{};
}

Stats stats()
{
    std::lock_guard lock(g_stats_mutex);
    return g_stats;
}

} // namespace hc::airplay::detail::stream
