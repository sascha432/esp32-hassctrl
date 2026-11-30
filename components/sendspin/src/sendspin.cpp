#include "hc/sendspin/sendspin.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>

#include "esp_attr.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hc/audio/audio.hpp"
#include "hc/network/network.hpp"
#include "hc/platform/settings.hpp"
#include "mdns.h"
#include "sendspin/artwork_role.h"
#include "sendspin/client.h"
#include "sendspin/controller_role.h"
#include "sendspin/metadata_role.h"
#include "sendspin/persistence_keys.h"
#include "sendspin/player_role.h"

namespace hc::sendspin {

namespace {

namespace ss = ::sendspin;

constexpr const char *kTag = "sendspin";
// the library's keys (pairing records, identity, output delay) and the settings, one namespace
constexpr const char *kNamespace = "sendspin";
constexpr const char *kSettingsKey = "settings";

// The task runs the library's main loop: its callbacks, the persistence writes (NVS, so the stack
// is internal RAM), the client's start and stop. It runs only while Sendspin is on: switched off,
// the device has the internal RAM it had without Sendspin. Below the audio task (5) and the
// library's own tasks (5, the player's 6): what it does can wait a little. Its stack: 4.2 KB used
// at most (2026-11-25, JC3248W535: the client's start with a new identity, pairing, playing),
// plus a quarter (docs/architecture.md section 4); console `sendspin` shows what is left.
constexpr uint32_t kStackSize = 5376;
constexpr UBaseType_t kPriority = 4;
// how often loop() runs while the client does; what it delivers (metadata, the artwork's time)
// needs no more
constexpr TickType_t kLoopTicks = pdMS_TO_TICKS(10);
// without a client the task only waits for a message
constexpr TickType_t kIdleTicks = pdMS_TO_TICKS(500);
constexpr uint32_t kNetworkPollMs = 500;
constexpr size_t kQueueLength = 8;

// The stream's formats in the order the device wants them: mono (one speaker), 16 bit, the
// player's two rates; FLAC first (a quarter of PCM's bytes, lossless), PCM as the fallback every
// server must offer. No Opus (CONFIG_SENDSPIN_ENABLE_OPUS off: flash and CPU).
constexpr uint8_t kChannels = 1;
constexpr uint8_t kBits = 16;
// Lead the server gives a stream at its start and after a seek: the library's own (priming
// silence, startup silence, the decoder's start) plus what the device holds behind
// on_audio_output(): the audio queue (audio::sync_write, about 85 ms at 48 kHz) and the DMA ring
// (21 ms at 48 kHz).
constexpr uint16_t kQueuedMs = 85 + 21;
constexpr uint16_t kLeadMs = ss::PlayerRoleConfig::pipeline_lead_time_ms(ss::PlayerRoleConfig::DEFAULT_EXTRA_STARTUP_SILENCE_MS) + kQueuedMs;
// the cover: a square the server scales the album's artwork into, larger than any screen shows it
// (the web shows it too); a JPEG of that size stays far below the cap
constexpr uint16_t kCoverPx = 256;
constexpr uint32_t kMaxCoverBytes = 64 * 1024;
// the pairing records kept: the least the protocol allows (each about 123 bytes of internal RAM)
constexpr size_t kPairingRecords = 5;

enum class MsgType : uint8_t { Settings, Forget, Command, Volume, Leave };

struct Msg {
    MsgType type;
    Command command;
    uint32_t value;
    Settings settings;
};

Config g_config;
QueueHandle_t g_queue = nullptr;
// the task while it runs; created and ended under g_task_mutex
std::mutex g_task_mutex;
TaskHandle_t g_task = nullptr;
std::atomic<bool> g_network_ready{false};

// What the other tasks read: under g_mutex. The status is filled by the task.
std::mutex g_mutex;
EXT_RAM_BSS_ATTR Status g_status;
formats::Cover g_cover;
// the cover the decode thread copied, shown when its time comes (on_image_display)
formats::Cover g_next_cover;
uint32_t g_cover_serial = 0;
Settings g_settings;
// the device's volume: the server is told when the client starts and when it changes
std::atomic<uint8_t> g_volume{0};

// The client and its player for the audio task's callbacks: under g_audio_mutex, which close()
// takes before the client goes, so no callback uses it after.
std::mutex g_audio_mutex;
ss::SendspinClient *g_client_for_audio = nullptr;
ss::PlayerRole *g_player_for_audio = nullptr;
std::atomic<uint32_t> g_played_frames{0};
// the audio task's stream was replaced by the player's music (audio::SyncReplaced)
std::atomic<bool> g_replaced{false};
// on_audio_output()'s samples mixed to mono, on the library's sync task only
EXT_RAM_BSS_ATTR int16_t g_mono[512];

// ------------------------------------------------------------------------------- the audio task

void on_played(uint32_t frames, int64_t finish_us)
{
    g_played_frames.fetch_add(frames, std::memory_order_relaxed);
    std::lock_guard lock(g_audio_mutex);
    if (g_player_for_audio != nullptr) {
        g_player_for_audio->notify_audio_played(frames, finish_us);
    }
}

// The player's music took the stream's place: the device leaves its group (the group plays on
// elsewhere; Music Assistant can take the device again).
void on_replaced()
{
    g_replaced.store(true);
    std::lock_guard lock(g_audio_mutex);
    if (g_client_for_audio != nullptr) {
        g_client_for_audio->leave();
    }
}

// the stream in components/audio is this component's while it plays (another's replaces it)
audio::SyncOwner g_sync{.played = on_played, .replaced = on_replaced};

// ------------------------------------------------------------------------------------- storage

// The library's keys whose values change with use are written later (the output delay Music
// Assistant sets, the server that played last); the identity and the pairing records are written
// and committed at once (docs/architecture.md section 9.3). A value waiting to be written is
// read from here, NVS still has the old one.
struct LaterValue {
    const char *key;
    size_t size;
    uint8_t data[32];
    bool valid;
};
LaterValue g_later[] = {
    {ss::persistence_keys::OUTPUT_DELAY, ss::persistence_keys::OUTPUT_DELAY_SIZE, {}, false},
    {ss::persistence_keys::LAST_PLAYED, ss::persistence_keys::LAST_PLAYED_SIZE, {}, false},
};

LaterValue *later_value(std::string_view key)
{
    for (LaterValue &value : g_later) {
        if (key == value.key) {
            return &value;
        }
    }
    return nullptr;
}

// the key as a C string; false for a key longer than NVS allows (none of the library's is)
bool key_name(std::string_view key, char (&out)[16])
{
    if (key.empty() || key.size() >= sizeof(out)) {
        return false;
    }
    std::memcpy(out, key.data(), key.size());
    out[key.size()] = 0;
    return true;
}

class Store final : public ss::SendspinPersistenceProvider {
public:
    std::optional<size_t> read_blob(std::string_view key, std::span<uint8_t> out) override
    {
        if (const LaterValue *value = later_value(key); value != nullptr && value->valid) {
            if (value->size > out.size()) {
                return std::nullopt;
            }
            std::memcpy(out.data(), value->data, value->size);
            return value->size;
        }
        char name[16];
        if (!key_name(key, name)) {
            return std::nullopt;
        }
        platform::Settings nvs(kNamespace, platform::Settings::Mode::Read);
        size_t size = out.size();
        if (!nvs.ok() || nvs.get_blob(name, out.data(), size) != ESP_OK) {
            return std::nullopt;
        }
        return size;
    }

    bool write_blob(std::string_view key, std::span<const uint8_t> data) override
    {
        char name[16];
        if (!key_name(key, name)) {
            return false;
        }
        if (LaterValue *value = later_value(key); value != nullptr && data.size() == value->size) {
            std::memcpy(value->data, data.data(), data.size());
            value->valid = true;
            return platform::set_blob_later(kNamespace, name, data.data(), data.size()) == ESP_OK;
        }
        platform::Settings nvs(kNamespace, platform::Settings::Mode::ReadWrite);
        return nvs.ok() && nvs.set_blob(name, data.data(), data.size()) == ESP_OK && nvs.commit() == ESP_OK;
    }
};

Store g_store;

Settings load_settings()
{
    Settings settings{};
    uint8_t stored[2] = {};
    size_t size = sizeof(stored);
    platform::Settings nvs(kNamespace, platform::Settings::Mode::Read);
    if (nvs.ok() && nvs.get_blob(kSettingsKey, stored, size) == ESP_OK && size == sizeof(stored)) {
        settings.enabled = stored[0] != 0;
        settings.unpaired = stored[1] != 0;
    }
    return settings;
}

void store_settings(const Settings &settings)
{
    const uint8_t stored[2] = {static_cast<uint8_t>(settings.enabled), static_cast<uint8_t>(settings.unpaired)};
    platform::set_blob_later(kNamespace, kSettingsKey, stored, sizeof(stored));
}

// ----------------------------------------------------------------------------------- the listener

template <size_t N>
void copy_text(char (&out)[N], std::optional<std::string_view> text)
{
    const std::string_view view = text.value_or(std::string_view{});
    const size_t length = std::min(view.size(), N - 1);
    std::memcpy(out, view.data(), length);
    out[length] = 0;
}

// a sample of `bytes` (1 to 4, little endian, signed) as 16 bits
int32_t sample16(const uint8_t *p, uint8_t bytes)
{
    switch (bytes) {
    case 1:
        return static_cast<int8_t>(p[0]) * 256;
    case 2:
        return static_cast<int16_t>(p[0] | (p[1] << 8));
    case 3:
        return static_cast<int16_t>(p[1] | (p[2] << 8));
    default:
        return static_cast<int16_t>(p[2] | (p[3] << 8));
    }
}

std::optional<Command> command_of(ss::SendspinControllerCommand command)
{
    using C = ss::SendspinControllerCommand;
    switch (command) {
    case C::PLAY:
        return Command::Play;
    case C::PAUSE:
        return Command::Pause;
    case C::STOP:
        return Command::Stop;
    case C::NEXT:
        return Command::Next;
    case C::PREVIOUS:
        return Command::Previous;
    case C::SEEK:
        return Command::Seek;
    case C::SHUFFLE:
        return Command::Shuffle;
    case C::UNSHUFFLE:
        return Command::Unshuffle;
    case C::REPEAT_OFF:
        return Command::RepeatOff;
    case C::REPEAT_ONE:
        return Command::RepeatOne;
    case C::REPEAT_ALL:
        return Command::RepeatAll;
    case C::SWITCH:
        return Command::Switch;
    default:
        // the group's volume and mute: the device has one volume, its own
        return std::nullopt;
    }
}

ss::SendspinControllerCommand library_command(Command command)
{
    using C = ss::SendspinControllerCommand;
    switch (command) {
    case Command::Play:
        return C::PLAY;
    case Command::Pause:
        return C::PAUSE;
    case Command::Stop:
        return C::STOP;
    case Command::Next:
        return C::NEXT;
    case Command::Previous:
        return C::PREVIOUS;
    case Command::Seek:
        return C::SEEK;
    case Command::Shuffle:
        return C::SHUFFLE;
    case Command::Unshuffle:
        return C::UNSHUFFLE;
    case Command::RepeatOff:
        return C::REPEAT_OFF;
    case Command::RepeatOne:
        return C::REPEAT_ONE;
    case Command::RepeatAll:
        return C::REPEAT_ALL;
    case Command::Switch:
        return C::SWITCH;
    }
    return C::PLAY;
}

// Every callback of the library. All but on_audio_output() and on_image_decode() run on the
// component's task (the library's main loop).
class Listener final : public ss::SendspinClientListener,
                       public ss::SendspinNetworkProvider,
                       public ss::PlayerRoleListener,
                       public ss::ControllerRoleListener,
                       public ss::MetadataRoleListener,
                       public ss::ArtworkRoleListener {
public:
    ss::SendspinClient *client = nullptr;

    // ---- client

    bool is_network_ready() override
    {
        return g_network_ready.load(std::memory_order_relaxed);
    }

    void on_group_state(const ss::GroupState &) override
    {
        const ss::GroupState group = client->group_state();
        std::lock_guard lock(g_mutex);
        copy_text(g_status.group, group.group_name);
        g_status.group_playing = group.playback_state == ss::SendspinPlaybackState::PLAYING;
    }

    void on_time_sync_updated(float error) override
    {
        std::lock_guard lock(g_mutex);
        g_status.clock_error_us = error;
        g_status.clock_synced = true;
    }

    // a time sync burst: its round trips measured without the radio's sleep in them
    void on_request_high_performance() override
    {
        network::hold_awake(network::AwakeHold::Stream, true);
    }

    void on_release_high_performance() override
    {
        network::hold_awake(network::AwakeHold::Stream, false);
    }

    void on_pairing_attempt(std::string_view) override
    {
        set_pairing(true);
    }

    void on_paired(std::string_view) override
    {
        ESP_LOGI(kTag, "paired");
        set_pairing(false);
    }

    void on_pairing_aborted(std::string_view, ss::SendspinPairAbortReason reason) override
    {
        ESP_LOGW(kTag, "pairing aborted (%d)", static_cast<int>(reason));
        set_pairing(false);
    }

    // the six digits, shown "482 913" (pairing.md asks for a 3-3 grouping)
    void on_pairing_code(std::string_view code, ss::SendspinPairingCodeFormat format) override
    {
        char text[8] = {};
        if (format == ss::SendspinPairingCodeFormat::DIGITS && code.size() == 6) {
            std::snprintf(text, sizeof(text), "%.3s %.3s", code.data(), code.data() + 3);
        }
        {
            std::lock_guard lock(g_mutex);
            std::memcpy(g_status.pairing_code, text, sizeof(text));
        }
        if (g_config.events.pairing_code != nullptr) {
            g_config.events.pairing_code(text);
        }
    }

    void on_clear_pairing_code() override
    {
        {
            std::lock_guard lock(g_mutex);
            g_status.pairing_code[0] = 0;
        }
        if (g_config.events.pairing_code != nullptr) {
            g_config.events.pairing_code("");
        }
    }

    // ---- player

    // On the library's sync task: the decoded PCM to the audio task's queue, mixed to mono 16 bit
    // where it is not (the device asks for that, a server may still send another format).
    size_t on_audio_output(std::span<const uint8_t> pcm, const ss::AudioFormat &format, uint32_t timeout_ms) override
    {
        const uint8_t bytes = format.bits_per_sample / 8;
        const size_t frame = static_cast<size_t>(format.channels) * bytes;
        if (frame == 0 || bytes > 4 || format.sample_rate == 0) {
            return 0;
        }
        if (format.channels == 1 && bytes == 2 && (reinterpret_cast<uintptr_t>(pcm.data()) & 1) == 0) {
            return audio::sync_write(g_sync, reinterpret_cast<const int16_t *>(pcm.data()), pcm.size() / 2,
                                     format.sample_rate, timeout_ms) *
                   2;
        }
        const size_t frames = std::min(pcm.size() / frame, std::size(g_mono));
        for (size_t i = 0; i < frames; i++) {
            const uint8_t *p = pcm.data() + i * frame;
            int32_t sum = 0;
            for (uint8_t c = 0; c < format.channels; c++) {
                sum += sample16(p + c * bytes, bytes);
            }
            g_mono[i] = static_cast<int16_t>(sum / format.channels);
        }
        return audio::sync_write(g_sync, g_mono, frames, format.sample_rate, timeout_ms) * frame;
    }

    // a stream starts: it plays as the music (a format change of a running one changes nothing
    // here, the audio queue takes the new rate when the old frames have played)
    void on_stream_start() override
    {
        if (!streaming_ || g_replaced.exchange(false)) {
            audio::sync_start(g_sync);
        }
        streaming_ = true;
        {
            std::lock_guard lock(g_mutex);
            g_status.streaming = true;
        }
        if (g_config.events.stream_start != nullptr) {
            g_config.events.stream_start();
        }
    }

    void on_stream_end() override
    {
        stop_stream();
    }

    void on_volume_changed(uint8_t volume) override
    {
        g_volume.store(volume);
        {
            std::lock_guard lock(g_mutex);
            g_status.volume = volume;
        }
        if (g_config.events.volume != nullptr) {
            g_config.events.volume(volume);
        }
    }

    void on_mute_changed(bool muted) override
    {
        audio::sync_set_muted(g_sync, muted);
        std::lock_guard lock(g_mutex);
        g_status.muted = muted;
    }

    void on_output_delay_changed(uint16_t delay_ms) override
    {
        std::lock_guard lock(g_mutex);
        g_status.delay_ms = delay_ms;
    }

    // ---- controller

    void on_controller_state(const ss::ServerStateControllerObject &state) override
    {
        uint32_t commands = 0;
        for (const ss::SendspinControllerCommand command : state.supported_commands) {
            if (const auto ours = command_of(command)) {
                commands |= bit(*ours);
            }
        }
        std::lock_guard lock(g_mutex);
        g_status.commands = commands;
        g_status.shuffle = state.shuffle;
        g_status.repeat = state.repeat == ss::SendspinRepeatMode::ONE   ? Repeat::One
                          : state.repeat == ss::SendspinRepeatMode::ALL ? Repeat::All
                                                                        : Repeat::Off;
        g_status.seek_max_ms = (commands & bit(Command::Seek)) != 0 ? state.seek_max_ms.value_or(0) : 0;
    }

    void on_controller_state_clear() override
    {
        std::lock_guard lock(g_mutex);
        g_status.commands = 0;
        g_status.seek_max_ms = 0;
    }

    // ---- metadata

    void on_track_metadata(const ss::TrackMetadata &metadata) override
    {
        std::lock_guard lock(g_mutex);
        copy_text(g_status.title, metadata.title);
        copy_text(g_status.artist, metadata.artist);
        copy_text(g_status.album, metadata.album);
        g_status.paused = metadata.progress.has_value() && metadata.progress->playback_speed == 0;
    }

    void on_metadata_clear() override
    {
        std::lock_guard lock(g_mutex);
        g_status.title[0] = 0;
        g_status.artist[0] = 0;
        g_status.album[0] = 0;
        g_status.paused = false;
    }

    // ---- artwork

    // On the library's decode thread: a copy of the JPEG for the screen and the web, which
    // decode it at the size they show it; shown when its time comes.
    void on_image_decode(uint8_t, const uint8_t *data, size_t length, ss::SendspinImageFormat format) override
    {
        if (length == 0 || length > kMaxCoverBytes) {
            return;
        }
        auto *copy = static_cast<uint8_t *>(heap_caps_malloc_prefer(length, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                                                    MALLOC_CAP_DEFAULT));
        if (copy == nullptr) {
            return;
        }
        std::memcpy(copy, data, length);
        formats::Cover cover;
        cover.data = std::shared_ptr<uint8_t>(copy, [](uint8_t *p) { heap_caps_free(p); });
        cover.size = length;
        cover.mime = format == ss::SendspinImageFormat::PNG ? "image/png" : "image/jpeg";
        std::lock_guard lock(g_mutex);
        g_next_cover = std::move(cover);
    }

    void on_image_display(uint8_t, uint32_t) override
    {
        std::lock_guard lock(g_mutex);
        if (g_next_cover.data) {
            g_cover = std::move(g_next_cover);
            g_next_cover = {};
            g_status.cover_serial = ++g_cover_serial;
        }
    }

    void on_image_clear(uint8_t) override
    {
        std::lock_guard lock(g_mutex);
        g_cover = {};
        g_next_cover = {};
        g_status.cover_serial = 0;
    }

    // a stream plays here: started, not ended, not replaced by the player's music
    bool streaming() const
    {
        return streaming_ && !g_replaced.load();
    }

    // the stream ends (or the client stops): the audio task's music ends with it
    void stop_stream()
    {
        if (streaming_) {
            audio::sync_stop(g_sync);
        }
        streaming_ = false;
        g_replaced.store(false);
        std::lock_guard lock(g_mutex);
        g_status.streaming = false;
    }

private:
    void set_pairing(bool on)
    {
        std::lock_guard lock(g_mutex);
        pairing_ = on;
        g_status.state = state_of(g_status.state);
    }

public:
    // the state from the client's: called with g_mutex held
    State state_of(State current) const
    {
        if (client == nullptr) {
            return State::Off;
        }
        if (pairing_ || g_status.pairing_code[0] != 0) {
            return State::Pairing;
        }
        (void)current;
        if (!client->is_connected()) {
            return State::Waiting;
        }
        // an unpaired server is let in only to pair, unless unpaired access is on
        return client->is_paired() || client->is_unpaired_access_enabled() ? State::Connected : State::NotPaired;
    }

private:
    bool streaming_ = false;
    bool pairing_ = false;
};

Listener g_listener;
std::unique_ptr<ss::SendspinClient> g_client;
// the client's mDNS service is announced
bool g_announced = false;

// ---------------------------------------------------------------------------------- the client

void announce(bool on)
{
    if (on == g_announced) {
        return;
    }
    if (on) {
        mdns_txt_item_t txt[] = {{"path", "/sendspin"}, {"name", g_config.name}};
        const esp_err_t err = mdns_service_add(g_config.name, "_sendspin", "_tcp", kPort, txt, std::size(txt));
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "mDNS service: %s", esp_err_to_name(err));
            return;
        }
    } else {
        mdns_service_remove("_sendspin", "_tcp");
    }
    g_announced = on;
}

bool open_client()
{
    ss::SendspinClientConfig config;
    config.name = g_config.name;
    if (g_config.product != nullptr) {
        config.product_name = g_config.product;
    }
    config.manufacturer = "hassctrl";
    if (g_config.version != nullptr) {
        config.software_version = g_config.version;
    }
    // the code shows on the screen; Music Assistant asks for it
    config.pairing_code_out_channels = {ss::SendspinPairingCodeChannel::DISPLAY};
    config.pairing_code_formats = {ss::SendspinPairingCodeFormat::DIGITS};
    config.max_pairing_records = kPairingRecords;
    config.server_port = kPort;
    config.server_max_connections = kConnections;
    // the library's task stacks in PSRAM: none of them writes the flash (the persistence runs on
    // this component's task), and the JC3248W535's internal RAM is short
    config.httpd_psram_stack = true;
    config.protocol_task_psram_stack = true;
    // its JSON documents in PSRAM too, not in a permanent 2 KB of internal RAM
    config.json_arena_size = 0;

    auto client = std::make_unique<ss::SendspinClient>(std::move(config));

    ss::PlayerRoleConfig player_config;
    player_config.audio_formats = {
        {ss::SendspinCodecFormat::FLAC, kChannels, 48000, kBits},
        {ss::SendspinCodecFormat::FLAC, kChannels, 44100, kBits},
        {ss::SendspinCodecFormat::PCM, kChannels, 48000, kBits},
        {ss::SendspinCodecFormat::PCM, kChannels, 44100, kBits},
    };
    player_config.required_lead_time_ms = kLeadMs;
    player_config.psram_stack = true;
    ss::PlayerRole &player = client->add_player(std::move(player_config));
    player.set_listener(&g_listener);

    client->add_controller().set_listener(&g_listener);
    client->add_metadata({.album_artist = false, .artwork_url = false}).set_listener(&g_listener);

    ss::ArtworkRoleConfig artwork_config;
    artwork_config.preferred_formats = {{.source = ss::SendspinImageSource::ALBUM,
                                         .format = ss::SendspinImageFormat::JPEG,
                                         .width = kCoverPx,
                                         .height = kCoverPx,
                                         .max_image_bytes = kMaxCoverBytes}};
    artwork_config.psram_stack = true;
    client->add_artwork(std::move(artwork_config)).set_listener(&g_listener);

    client->set_listener(&g_listener);
    client->set_network_provider(&g_listener);
    client->set_persistence_provider(&g_store);
    client->set_unpaired_access_enabled(g_settings.unpaired);
    g_listener.client = client.get();
    if (!client->start()) {
        ESP_LOGE(kTag, "client did not start");
        g_listener.client = nullptr;
        return false;
    }
    client->player()->update_volume(g_volume.load());
    {
        std::lock_guard lock(g_audio_mutex);
        g_client_for_audio = client.get();
        g_player_for_audio = client->player();
    }
    g_client = std::move(client);
    announce(true);
    ESP_LOGI(kTag, "on, port %u", kPort);
    return true;
}

void close_client()
{
    if (!g_client) {
        return;
    }
    announce(false);
    {
        std::lock_guard lock(g_audio_mutex);
        g_client_for_audio = nullptr;
        g_player_for_audio = nullptr;
    }
    // goodbye to the server, the library's tasks end; the stream's callbacks come from in here
    g_client->stop();
    g_listener.stop_stream();
    g_listener.client = nullptr;
    g_client.reset();
    std::lock_guard lock(g_mutex);
    const Settings settings = g_status.settings;
    g_status = Status{};
    g_status.settings = settings;
    g_cover = {};
    g_next_cover = {};
    ESP_LOGI(kTag, "off");
}

// The pairing records go (the identity stays, so Music Assistant sees the same device): the client
// is made anew, the library reads its records only when it is.
void forget()
{
    const bool was_open = static_cast<bool>(g_client);
    close_client();
    platform::Settings nvs(kNamespace, platform::Settings::Mode::ReadWrite);
    if (nvs.ok()) {
        // every slot a larger record count than ours ever used (the library's default is 12)
        for (size_t slot = 0; slot < ss::SendspinClientConfig::DEFAULT_MAX_PAIRING_RECORDS; slot++) {
            char name[16];
            if (key_name(ss::persistence_keys::RecordSlotKey(slot).view(), name)) {
                nvs.erase(name);
            }
        }
        nvs.erase(ss::persistence_keys::RECORD_ORDER);
        nvs.erase(ss::persistence_keys::LAST_PLAYED);
        nvs.commit();
    }
    if (LaterValue *value = later_value(ss::persistence_keys::LAST_PLAYED)) {
        value->valid = false;
    }
    ESP_LOGI(kTag, "pairings forgotten");
    if (was_open) {
        open_client();
    }
}

void apply(const Settings &settings)
{
    const Settings before = g_settings;
    g_settings = settings;
    {
        std::lock_guard lock(g_mutex);
        g_status.settings = settings;
    }
    if (settings.enabled && !g_client) {
        open_client();
    } else if (!settings.enabled && g_client) {
        close_client();
    } else if (g_client && settings.unpaired != before.unpaired) {
        g_client->set_unpaired_access_enabled(settings.unpaired);
    }
}

void send(Command command, uint32_t value)
{
    if (!g_client || g_client->controller() == nullptr) {
        return;
    }
    ss::ClientCommandControllerObject object{.command = library_command(command)};
    if (command == Command::Seek) {
        object.position_ms = value;
    }
    g_client->controller()->send_command(object);
}

void set_device_volume(uint8_t volume)
{
    if (!g_client) {
        return;
    }
    ss::PlayerRole *player = g_client->player();
    player->update_volume(volume);
    // a volume the user chose: the player is heard again
    if (player->get_muted()) {
        player->update_muted(false);
        audio::sync_set_muted(g_sync, false);
    }
}

void handle(const Msg &msg)
{
    switch (msg.type) {
    case MsgType::Settings:
        apply(msg.settings);
        break;
    case MsgType::Forget:
        forget();
        break;
    case MsgType::Command:
        send(msg.command, msg.value);
        break;
    case MsgType::Volume:
        set_device_volume(g_volume.load());
        break;
    case MsgType::Leave:
        if (g_client) {
            g_client->leave();
        }
        break;
    }
}

// what the client says now, for status()
void refresh()
{
    const ss::PlayerRole *player = g_client->player();
    const ss::MetadataRole *metadata = g_client->metadata();
    const auto info = player->stream_info();
    const auto server = g_client->server_information();
    uint32_t rate = 0;
    const size_t queued = audio::sync_queued(rate);
    std::lock_guard lock(g_mutex);
    g_status.state = g_listener.state_of(g_status.state);
    g_status.streaming = g_listener.streaming();
    g_status.paired = g_client->is_paired();
    copy_text(g_status.server, server ? std::optional<std::string_view>(server->name) : std::optional<std::string_view>());
    g_status.position_ms = metadata->get_track_progress_ms();
    g_status.duration_ms = metadata->get_track_duration_ms();
    g_status.volume = player->get_volume();
    g_status.muted = player->get_muted();
    g_status.delay_ms = player->get_output_delay_ms();
    if (info) {
        const char *codec = info->codec == ss::SendspinCodecFormat::FLAC  ? "FLAC"
                            : info->codec == ss::SendspinCodecFormat::PCM ? "PCM"
                            : info->codec == ss::SendspinCodecFormat::OPUS ? "Opus"
                                                                            : "?";
        std::snprintf(g_status.codec, sizeof(g_status.codec), "%s", codec);
        g_status.rate = info->sample_rate;
        g_status.channels = info->channels;
        g_status.bits = info->bit_depth;
    } else {
        g_status.codec[0] = 0;
        g_status.rate = 0;
        g_status.channels = 0;
        g_status.bits = 0;
    }
    g_status.played_frames = g_played_frames.load(std::memory_order_relaxed);
    g_status.queued_frames = queued;
}

// Off and nothing left to do: the task ends (its stack is internal RAM). false while a message
// waits, which the task handles first.
bool end_task()
{
    std::lock_guard lock(g_task_mutex);
    if (uxQueueMessagesWaiting(g_queue) != 0) {
        return false;
    }
    g_task = nullptr;
    return true;
}

void task(void *)
{
    uint32_t polled_at = 0;
    for (;;) {
        Msg msg;
        if (xQueueReceive(g_queue, &msg, g_client ? kLoopTicks : kIdleTicks) == pdTRUE) {
            do {
                handle(msg);
            } while (xQueueReceive(g_queue, &msg, 0) == pdTRUE);
        }
        if (!g_client && !g_settings.enabled && end_task()) {
            break;
        }
        const uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
        if (now - polled_at >= kNetworkPollMs) {
            polled_at = now;
            g_network_ready.store(network::status().state == network::StaState::Connected, std::memory_order_relaxed);
        }
        if (g_client) {
            g_client->loop();
            refresh();
        }
        std::lock_guard lock(g_mutex);
        g_status.stack_unused = uxTaskGetStackHighWaterMark(nullptr);
    }
    vTaskDelete(nullptr);
}

// A message to the task. Settings and Forget start it when it does not run (the client starts
// there, NVS is written there); the others are for a running client and go without it.
bool post(const Msg &msg)
{
    if (g_queue == nullptr) {
        return false;
    }
    {
        std::lock_guard lock(g_task_mutex);
        if (g_task == nullptr) {
            if (msg.type != MsgType::Settings && msg.type != MsgType::Forget) {
                return false;
            }
            if (xTaskCreate(task, "sendspin", kStackSize, nullptr, kPriority, &g_task) != pdPASS) {
                g_task = nullptr;
                ESP_LOGE(kTag, "no memory for the task");
                return false;
            }
        }
    }
    return xQueueSend(g_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE;
}

} // namespace

esp_err_t start(const Config &config)
{
    ESP_RETURN_ON_FALSE(g_queue == nullptr, ESP_ERR_INVALID_STATE, kTag, "started twice");
    ESP_RETURN_ON_FALSE(config.name != nullptr, ESP_ERR_INVALID_ARG, kTag, "no name");
    g_config = config;
    g_volume.store(config.volume);
    const Settings settings = load_settings();
    {
        std::lock_guard lock(g_mutex);
        g_status = Status{};
        g_status.settings = settings;
    }
    g_queue = xQueueCreate(kQueueLength, sizeof(Msg));
    ESP_RETURN_ON_FALSE(g_queue != nullptr, ESP_ERR_NO_MEM, kTag, "queue");
    // on: the task starts and the client with it; off: nothing runs
    if (settings.enabled) {
        post({.type = MsgType::Settings, .command = Command::Play, .value = 0, .settings = settings});
    }
    return ESP_OK;
}

Settings settings()
{
    std::lock_guard lock(g_mutex);
    return g_status.settings;
}

void set_settings(const Settings &settings)
{
    {
        std::lock_guard lock(g_mutex);
        g_status.settings = settings;
    }
    store_settings(settings);
    post({.type = MsgType::Settings, .command = Command::Play, .value = 0, .settings = settings});
}

void forget_pairings()
{
    post({.type = MsgType::Forget, .command = Command::Play, .value = 0, .settings = {}});
}

bool command(Command command, uint32_t value)
{
    {
        std::lock_guard lock(g_mutex);
        if (g_status.state != State::Connected || (g_status.commands & bit(command)) == 0) {
            return false;
        }
    }
    return post({.type = MsgType::Command, .command = command, .value = value, .settings = {}});
}

void set_volume(uint8_t volume)
{
    g_volume.store(volume);
    post({.type = MsgType::Volume, .command = Command::Play, .value = volume, .settings = {}});
}

void leave()
{
    post({.type = MsgType::Leave, .command = Command::Play, .value = 0, .settings = {}});
}

Status status()
{
    std::lock_guard lock(g_mutex);
    return g_status;
}

formats::Cover cover(uint32_t &serial)
{
    std::lock_guard lock(g_mutex);
    serial = g_status.cover_serial;
    return g_cover;
}

} // namespace hc::sendspin
