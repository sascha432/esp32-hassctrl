#include "ui_player.hpp"

#if CONFIG_HC_UI_PLAYER

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "hc/audio/audio.hpp"
#include "hc/core/image.hpp"
#include "hc/hass/hass.hpp"
#include "hc/player/player.hpp"
#if CONFIG_HC_SENDSPIN
#include "hc/sendspin/sendspin.hpp"
#endif
#if CONFIG_HC_AIRPLAY
#include "hc/airplay/airplay.hpp"
#endif
#include "lvgl.h"
#include "ui_sound.hpp"

// LVGL's lodepng (CONFIG_LV_USE_PNG, selected by CONFIG_HC_UI_PLAYER): C, and its header declares
// C++ wrappers besides, so the two functions are declared here
extern "C" unsigned lodepng_decode32(unsigned char **out, unsigned *w, unsigned *h, const unsigned char *in,
                                     size_t insize);
extern "C" const char *lodepng_error_text(unsigned code);

namespace ui_player {

namespace {

constexpr const char *kTag = "player";
// a folder of the media library comes within this
constexpr uint32_t kBrowseTimeoutMs = 10000;

hc::ui::PlayerState state_of(hc::audio::MediaState state)
{
    switch (state) {
    case hc::audio::MediaState::Idle:
        return hc::ui::PlayerState::Idle;
    case hc::audio::MediaState::Playing:
        return hc::ui::PlayerState::Playing;
    case hc::audio::MediaState::Paused:
        return hc::ui::PlayerState::Paused;
    case hc::audio::MediaState::Failed:
        return hc::ui::PlayerState::Failed;
    case hc::audio::MediaState::Buffering:
        return hc::ui::PlayerState::Buffering;
    case hc::audio::MediaState::Interrupted:
        return hc::ui::PlayerState::Interrupted;
    }
    return hc::ui::PlayerState::Idle;
}

// A PNG as RGB565 (the display's lv_color_t), its alpha over black; the whole picture.
hc::core::Pixels decode_png(const uint8_t *png, size_t size, uint32_t &width, uint32_t &height)
{
    unsigned char *rgba = nullptr;
    unsigned w = 0;
    unsigned h = 0;
    const unsigned error = lodepng_decode32(&rgba, &w, &h, png, size);
    if (error != 0 || rgba == nullptr) {
        ESP_LOGW(kTag, "cover: %s", lodepng_error_text(error));
        lv_mem_free(rgba);
        return nullptr;
    }
    hc::core::Pixels pixels = hc::core::allocate_pixels(static_cast<size_t>(w) * h);
    if (pixels) {
        for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
            const unsigned char *p = rgba + i * 4;
            const unsigned a = p[3];
            pixels.get()[i] = lv_color_make(p[0] * a / 255, p[1] * a / 255, p[2] * a / 255).full;
        }
    }
    lv_mem_free(rgba);
    width = w;
    height = h;
    return pixels;
}

// A cover as the tags or Music Assistant have it (JPEG or PNG), as a square of `size`.
bool decode_cover(const hc::formats::Cover &cover, uint16_t size, hc::core::Image &out)
{
    if (!cover.data || size == 0) {
        return false;
    }
    if (cover.mime == "image/jpeg") {
        return hc::hass::decode_jpeg(cover.data.get(), cover.size, size, size, LV_COLOR_16_SWAP != 0, out);
    }
    if (cover.mime != "image/png") {
        return false;
    }
    uint32_t width = 0;
    uint32_t height = 0;
    const hc::core::Pixels whole = decode_png(cover.data.get(), cover.size, width, height);
    if (!whole) {
        return false;
    }
    hc::core::Pixels pixels = hc::core::allocate_pixels(static_cast<size_t>(size) * size);
    if (!pixels) {
        return false;
    }
    hc::core::cover_copy(whole.get(), width, height, pixels.get(), size, size);
    out.width = size;
    out.height = size;
    out.pixels = std::move(pixels);
    return true;
}

const char *state_name(hc::ui::PlayerState state)
{
    switch (state) {
    case hc::ui::PlayerState::Idle:
        return "idle";
    case hc::ui::PlayerState::Playing:
        return "playing";
    case hc::ui::PlayerState::Paused:
        return "paused";
    case hc::ui::PlayerState::Failed:
        return "failed";
    case hc::ui::PlayerState::Buffering:
        return "buffering";
    case hc::ui::PlayerState::Interrupted:
        return "interrupted";
    }
    return "idle";
}

// What the Player pages show and control: an AirPlay sender's music, Music Assistant's stream or
// the device's own player. The last one to start music wins, so one source plays at a time;
// source() is the one shown.
enum class Control : uint8_t { Toggle, Seek, Next, Previous, Stop, Shuffle, Repeat };

struct Source {
    // its name on the web (PlayerStatus::source)
    const char *name;
    // another source's music plays here now; holds: it has a track paused there (shown while
    // nothing plays and the device's own player has nothing loaded); nullptr: the device's own
    bool (*plays)();
    bool (*holds)();
    void (*info)(hc::ui::PlayerInfo &out);
    // value: Seek the position (ms), Shuffle 1 (on) or 0, Repeat a hc::ui::PlayerRepeat
    void (*control)(Control control, uint32_t value);
    // the cover of what plays (JPEG or PNG), empty without one
    hc::formats::Cover (*cover)();
    // the titles of up to `max` items that come next
    hc::memory::Vector<hc::memory::String> (*upcoming)(size_t max);
};

#if CONFIG_HC_SENDSPIN || CONFIG_HC_AIRPLAY
// another source's queue is its own: nothing comes next here while its music is shown
hc::memory::Vector<hc::memory::String> no_upcoming(size_t)
{
    return {};
}
#endif

#if CONFIG_HC_AIRPLAY
// ---- an AirPlay sender's music (components/airplay)

bool airplay_plays()
{
    return hc::airplay::status().state == hc::airplay::State::Playing;
}

bool airplay_holds()
{
    const hc::airplay::Status s = hc::airplay::status();
    return s.state == hc::airplay::State::Connected && s.title[0] != 0;
}

void airplay_info(hc::ui::PlayerInfo &out)
{
    const hc::airplay::Status s = hc::airplay::status();
    const hc::audio::MediaState media = hc::audio::media_status().state;
    out.state = s.state != hc::airplay::State::Playing        ? hc::ui::PlayerState::Paused
                : media == hc::audio::MediaState::Interrupted ? hc::ui::PlayerState::Interrupted
                                                              : hc::ui::PlayerState::Playing;
    out.position_ms = s.position_ms;
    out.duration_ms = s.duration_ms;
    // one item: the pages show its title (none is "Nothing plays")
    out.index = 0;
    out.count = 1;
    out.shuffle = false;
    out.repeat = hc::ui::PlayerRepeat::Off;
    std::snprintf(out.title, sizeof(out.title), "%s", s.title);
    std::snprintf(out.artist, sizeof(out.artist), "%s", s.artist);
    std::snprintf(out.album, sizeof(out.album), "%s", s.album);
    out.error[0] = 0;
    out.cover_serial = s.cover_serial;
    out.music_assistant = hc::ui::MusicAssistant::None;
    out.airplay = true;
    out.group[0] = 0;
    out.can_seek = false;
    out.can_switch = false;
    out.muted = s.muted;
}

// to the sender's remote control (DACP); it has no seek, shuffle or repeat
void airplay_control(Control control, uint32_t)
{
    switch (control) {
    case Control::Toggle:
        hc::airplay::command(hc::airplay::Command::Toggle);
        break;
    case Control::Next:
        hc::airplay::command(hc::airplay::Command::Next);
        break;
    case Control::Previous:
        hc::airplay::command(hc::airplay::Command::Previous);
        break;
    case Control::Stop:
        hc::airplay::command(hc::airplay::Command::Stop);
        break;
    case Control::Seek:
    case Control::Shuffle:
    case Control::Repeat:
        break;
    }
}

hc::formats::Cover airplay_cover()
{
    uint32_t serial = 0;
    return hc::airplay::cover(serial);
}

constexpr Source kAirplay{.name = "airplay",
                          .plays = airplay_plays,
                          .holds = airplay_holds,
                          .info = airplay_info,
                          .control = airplay_control,
                          .cover = airplay_cover,
                          .upcoming = no_upcoming};
#endif

#if CONFIG_HC_SENDSPIN
// ---- Music Assistant's stream (components/sendspin)

// it plays here; it holds a track Music Assistant has for the device (paused there)
bool sendspin_plays()
{
    const hc::sendspin::Status s = hc::sendspin::status();
    return s.state == hc::sendspin::State::Connected && s.streaming;
}

bool sendspin_holds()
{
    const hc::sendspin::Status s = hc::sendspin::status();
    return s.state == hc::sendspin::State::Connected && s.title[0] != 0;
}

void sendspin_info(hc::ui::PlayerInfo &out)
{
    const hc::sendspin::Status s = hc::sendspin::status();
    const hc::audio::MediaState media = hc::audio::media_status().state;
    out.state = s.paused || !s.streaming                  ? hc::ui::PlayerState::Paused
                : media == hc::audio::MediaState::Interrupted ? hc::ui::PlayerState::Interrupted
                                                              : hc::ui::PlayerState::Playing;
    out.position_ms = s.position_ms;
    out.duration_ms = s.duration_ms;
    // one item: the pages show its title (none is "Nothing plays")
    out.index = 0;
    out.count = 1;
    out.shuffle = s.shuffle;
    out.repeat = s.repeat == hc::sendspin::Repeat::All   ? hc::ui::PlayerRepeat::All
                 : s.repeat == hc::sendspin::Repeat::One ? hc::ui::PlayerRepeat::One
                                                         : hc::ui::PlayerRepeat::Off;
    std::snprintf(out.title, sizeof(out.title), "%s", s.title);
    std::snprintf(out.artist, sizeof(out.artist), "%s", s.artist);
    std::snprintf(out.album, sizeof(out.album), "%s", s.album);
    out.error[0] = 0;
    out.cover_serial = s.cover_serial;
    out.music_assistant = hc::ui::MusicAssistant::Plays;
    out.airplay = false;
    std::snprintf(out.group, sizeof(out.group), "%s", s.group);
    out.can_seek = s.seek_max_ms > 0;
    out.can_switch = (s.commands & hc::sendspin::bit(hc::sendspin::Command::Switch)) != 0;
    out.muted = s.muted;
}

void sendspin_control(Control control, uint32_t value)
{
    using hc::sendspin::Command;
    switch (control) {
    case Control::Toggle: {
        const hc::sendspin::Status s = hc::sendspin::status();
        hc::sendspin::command(s.streaming && !s.paused ? Command::Pause : Command::Play);
        break;
    }
    case Control::Seek:
        hc::sendspin::command(Command::Seek, value);
        break;
    case Control::Next:
        hc::sendspin::command(Command::Next);
        break;
    case Control::Previous:
        hc::sendspin::command(Command::Previous);
        break;
    case Control::Stop:
        hc::sendspin::command(Command::Stop);
        break;
    case Control::Shuffle:
        hc::sendspin::command(value != 0 ? Command::Shuffle : Command::Unshuffle);
        break;
    case Control::Repeat: {
        const auto repeat = static_cast<hc::ui::PlayerRepeat>(value);
        hc::sendspin::command(repeat == hc::ui::PlayerRepeat::All   ? Command::RepeatAll
                              : repeat == hc::ui::PlayerRepeat::One ? Command::RepeatOne
                                                                    : Command::RepeatOff);
        break;
    }
    }
}

hc::formats::Cover sendspin_cover()
{
    uint32_t serial = 0;
    return hc::sendspin::cover(serial);
}

constexpr Source kSendspin{.name = "music_assistant",
                           .plays = sendspin_plays,
                           .holds = sendspin_holds,
                           .info = sendspin_info,
                           .control = sendspin_control,
                           .cover = sendspin_cover,
                           .upcoming = no_upcoming};
#endif

// ---- the device's own player (components/player)

void device_info(hc::ui::PlayerInfo &out)
{
#if CONFIG_HC_SENDSPIN
    // Music Assistant could take over, and the page can switch to a group that plays
    const hc::sendspin::Status sendspin = hc::sendspin::status();
    out.music_assistant = sendspin.state == hc::sendspin::State::Connected ? hc::ui::MusicAssistant::Ready
                                                                           : hc::ui::MusicAssistant::None;
    out.can_switch = out.music_assistant == hc::ui::MusicAssistant::Ready &&
                     (sendspin.commands & hc::sendspin::bit(hc::sendspin::Command::Switch)) != 0;
#else
    out.music_assistant = hc::ui::MusicAssistant::None;
    out.can_switch = false;
#endif
    out.airplay = false;
    out.group[0] = 0;
    out.muted = false;
    const hc::player::Status s = hc::player::status();
    out.state = state_of(s.state);
    out.position_ms = s.position_ms;
    out.duration_ms = s.duration_ms;
    out.index = static_cast<uint16_t>(s.index);
    out.count = static_cast<uint16_t>(std::min<size_t>(s.count, UINT16_MAX));
    out.shuffle = s.shuffle;
    out.repeat = static_cast<hc::ui::PlayerRepeat>(s.repeat);
    std::snprintf(out.title, sizeof(out.title), "%s", s.title.c_str());
    std::snprintf(out.artist, sizeof(out.artist), "%s", s.artist.c_str());
    std::snprintf(out.album, sizeof(out.album), "%s", s.album.c_str());
    std::snprintf(out.error, sizeof(out.error), "%s", s.error.c_str());
    out.error_serial = s.error_serial;
    // the tags' cover belongs to what plays; nothing loaded, no cover
    uint32_t serial = 0;
    hc::player::tags(serial);
    out.cover_serial = hc::player::active() ? serial : 0;
    out.can_seek = out.duration_ms > 0;
}

void device_control(Control control, uint32_t value)
{
    switch (control) {
    case Control::Toggle:
        hc::player::toggle();
        break;
    case Control::Seek:
        hc::player::seek(value);
        break;
    case Control::Next:
        hc::player::next();
        break;
    case Control::Previous:
        hc::player::previous();
        break;
    case Control::Stop:
        hc::player::stop();
        break;
    case Control::Shuffle:
        hc::player::set_shuffle(value != 0);
        break;
    case Control::Repeat:
        hc::player::set_repeat(static_cast<hc::player::Repeat>(value));
        break;
    }
}

// the tags' cover; nothing loaded, no cover
hc::formats::Cover device_cover()
{
    uint32_t serial = 0;
    const auto tags = hc::player::tags(serial);
    return hc::player::active() && tags ? tags->cover : hc::formats::Cover{};
}

hc::memory::Vector<hc::memory::String> device_upcoming(size_t max)
{
    return hc::player::upcoming(max);
}

constexpr Source kDevice{.name = "device",
                         .plays = nullptr,
                         .holds = nullptr,
                         .info = device_info,
                         .control = device_control,
                         .cover = device_cover,
                         .upcoming = device_upcoming};

// the others than the device's own player, in the order they are asked
constexpr const Source *kRemotes[] = {
#if CONFIG_HC_AIRPLAY
    &kAirplay,
#endif
#if CONFIG_HC_SENDSPIN
    &kSendspin,
#endif
    nullptr,
};

// The source the pages show: another one whose music plays here, else the device's own player
// with something loaded, else another one that holds a paused track, else the device's own.
const Source &source()
{
    for (const Source *remote : kRemotes) {
        if (remote != nullptr && remote->plays()) {
            return *remote;
        }
    }
    if (!hc::player::active()) {
        for (const Source *remote : kRemotes) {
            if (remote != nullptr && remote->holds()) {
                return *remote;
            }
        }
    }
    return kDevice;
}

void web_status(hc::webserver::PlayerStatus &out)
{
    const Source &shown = source();
    hc::ui::PlayerInfo info{};
    shown.info(info);
    hc::ui::SoundSettings sound{};
    ui_sound::sound_settings(sound);
    out.state = state_name(info.state);
    out.position_ms = info.position_ms;
    out.duration_ms = info.duration_ms;
    out.index = info.index;
    out.count = info.count;
    out.shuffle = info.shuffle;
    out.repeat = info.repeat == hc::ui::PlayerRepeat::All ? "all" : info.repeat == hc::ui::PlayerRepeat::One ? "one" : "off";
    out.volume = sound.volume;
    std::snprintf(out.title, sizeof(out.title), "%s", info.title);
    std::snprintf(out.artist, sizeof(out.artist), "%s", info.artist);
    std::snprintf(out.album, sizeof(out.album), "%s", info.album);
    std::snprintf(out.error, sizeof(out.error), "%s", info.error);
    out.error_serial = info.error_serial;
    out.cover_serial = info.cover_serial;
    out.source = shown.name;
    std::snprintf(out.group, sizeof(out.group), "%s", info.group);
    out.can_seek = info.can_seek;
    out.can_switch = info.can_switch;
    out.muted = info.muted;
}

void web_command(hc::webserver::PlayerCommand command)
{
    switch (command) {
    case hc::webserver::PlayerCommand::Toggle:
        source().control(Control::Toggle, 0);
        break;
    case hc::webserver::PlayerCommand::Next:
        source().control(Control::Next, 0);
        break;
    case hc::webserver::PlayerCommand::Previous:
        source().control(Control::Previous, 0);
        break;
    case hc::webserver::PlayerCommand::Stop:
        source().control(Control::Stop, 0);
        break;
    case hc::webserver::PlayerCommand::Switch:
        // the switch to a group of Music Assistant, whatever plays
#if CONFIG_HC_SENDSPIN
        hc::sendspin::command(hc::sendspin::Command::Switch);
#endif
        break;
    }
}

// as the Sound page sets it: stored after 10 s (docs/architecture.md section 9.3)
void web_set_volume(uint8_t volume)
{
    hc::ui::SoundSettings sound{};
    ui_sound::sound_settings(sound);
    sound.volume = volume;
    ui_sound::set_sound_settings(sound);
}

char *web_cover(size_t &length, char *mime, size_t mime_size)
{
    const hc::formats::Cover cover = source().cover();
    if (!cover.data || cover.size == 0) {
        return nullptr;
    }
    char *data = static_cast<char *>(hc::memory::allocate_large(cover.size));
    if (data == nullptr) {
        return nullptr;
    }
    std::memcpy(data, cover.data.get(), cover.size);
    length = cover.size;
    std::snprintf(mime, mime_size, "%s", cover.mime.c_str());
    return data;
}

hc::memory::Vector<hc::memory::String> web_upcoming(size_t max)
{
    return source().upcoming(max);
}

const hc::webserver::PlayerAccess kWebAccess{
    .status = web_status,
    .upcoming = web_upcoming,
    .command = web_command,
    .seek = seek,
    .set_shuffle = set_shuffle,
    .set_repeat = [](uint8_t repeat) { set_repeat(static_cast<hc::ui::PlayerRepeat>(repeat)); },
    .set_volume = web_set_volume,
    .cover = web_cover,
};

} // namespace

#if CONFIG_HC_SDCARD
bool play_file(const char *path)
{
    return hc::player::play_file(path);
}

bool play_folder(const char *path, std::string_view title)
{
    return hc::player::play_folder(path, title);
}
#endif

bool play_media_folder(std::string_view id, std::string_view title)
{
    return hc::player::play_media_folder(id, title);
}

void play_media(const hc::core::MediaList &folder, size_t index)
{
    // a playlist plays its entries
    if (index < folder.items.size() && hc::player::is_media_playlist(folder.items[index])) {
        hc::player::play_media_playlist(folder.items[index].id, folder.items[index].title);
        return;
    }
    hc::memory::Vector<hc::player::Item> items;
    size_t start = 0;
    for (size_t i = 0; i < folder.items.size(); i++) {
        const hc::core::MediaItem &entry = folder.items[i];
        if (!hc::player::playable_media(entry)) {
            continue;
        }
        if (i == index) {
            start = items.size();
        }
        hc::player::Item item;
        item.origin = hc::player::Origin::Media;
        item.location = entry.id;
        item.title = entry.title;
        // "01 - Engel.mp3" until the tags come
        const size_t dot = item.title.find_last_of('.');
        if (dot != hc::memory::String::npos && dot > 0) {
            item.title.resize(dot);
        }
        items.push_back(std::move(item));
    }
    if (!items.empty()) {
        hc::player::play(std::move(items), start);
    }
}

// The controls go to what the pages show (source()).
void toggle()
{
    source().control(Control::Toggle, 0);
}

void seek(uint32_t ms)
{
    source().control(Control::Seek, ms);
}

void next()
{
    source().control(Control::Next, 0);
}

void previous()
{
    source().control(Control::Previous, 0);
}

void stop()
{
    source().control(Control::Stop, 0);
}

void set_shuffle(bool shuffle)
{
    source().control(Control::Shuffle, shuffle ? 1 : 0);
}

void set_repeat(hc::ui::PlayerRepeat repeat)
{
    source().control(Control::Repeat, static_cast<uint32_t>(repeat));
}

void info(hc::ui::PlayerInfo &out)
{
    source().info(out);
}

bool spectrum(float *bands, size_t count)
{
    return hc::audio::media_spectrum(bands, count);
}

bool supports(const char *name)
{
    return hc::player::playable(name);
}

bool is_playlist(const char *name)
{
    return hc::player::is_playlist(name);
}

bool plays_media(const hc::core::MediaItem &item)
{
    return hc::player::playable_media(item);
}

bool is_media_playlist(const hc::core::MediaItem &item)
{
    return hc::player::is_media_playlist(item);
}

bool cover(uint16_t size, hc::core::Image &out)
{
    return decode_cover(source().cover(), size, out);
}

void browse(std::string_view id, uint32_t generation)
{
    hc::hass::browse_media(id, kBrowseTimeoutMs, generation);
}

#if CONFIG_HC_SENDSPIN
void sendspin_status(hc::ui::SendspinInfo &out)
{
    const hc::sendspin::Status s = hc::sendspin::status();
    switch (s.state) {
    case hc::sendspin::State::Off:
        out.state = hc::ui::SendspinState::Off;
        break;
    case hc::sendspin::State::Waiting:
        out.state = hc::ui::SendspinState::Waiting;
        break;
    case hc::sendspin::State::Pairing:
        out.state = hc::ui::SendspinState::Pairing;
        break;
    case hc::sendspin::State::NotPaired:
        out.state = hc::ui::SendspinState::NotPaired;
        break;
    case hc::sendspin::State::Connected:
        out.state = hc::ui::SendspinState::Connected;
        break;
    }
    out.enabled = s.settings.enabled;
    out.unpaired = s.settings.unpaired;
    std::snprintf(out.server, sizeof(out.server), "%s", s.server);
    std::snprintf(out.group, sizeof(out.group), "%s", s.group);
    out.delay_ms = s.delay_ms;
    std::snprintf(out.pairing_code, sizeof(out.pairing_code), "%s", s.pairing_code);
}

void set_sendspin(bool enabled, bool unpaired)
{
    hc::sendspin::Settings settings = hc::sendspin::settings();
    settings.enabled = enabled;
    settings.unpaired = unpaired;
    hc::sendspin::set_settings(settings);
}

void sendspin_forget()
{
    hc::sendspin::forget_pairings();
}

void switch_group()
{
    hc::sendspin::command(hc::sendspin::Command::Switch);
}

namespace {

const char *sendspin_state_name(hc::sendspin::State state)
{
    switch (state) {
    case hc::sendspin::State::Off:
        return "off";
    case hc::sendspin::State::Waiting:
        return "waiting";
    case hc::sendspin::State::Pairing:
        return "pairing";
    case hc::sendspin::State::NotPaired:
        return "not_paired";
    case hc::sendspin::State::Connected:
        return "connected";
    }
    return "off";
}

void sendspin_web_status(hc::webserver::SendspinStatus &out)
{
    const hc::sendspin::Status s = hc::sendspin::status();
    out.state = sendspin_state_name(s.state);
    out.enabled = s.settings.enabled;
    out.unpaired = s.settings.unpaired;
    out.paired = s.paired;
    std::snprintf(out.server, sizeof(out.server), "%s", s.server);
    std::snprintf(out.group, sizeof(out.group), "%s", s.group);
    std::snprintf(out.codec, sizeof(out.codec), "%s", s.streaming ? s.codec : "");
    out.rate = s.streaming ? s.rate : 0;
    out.channels = s.streaming ? s.channels : 0;
    out.delay_ms = s.delay_ms;
}

const hc::webserver::SendspinAccess kSendspinWebAccess{
    .status = sendspin_web_status,
    .set = set_sendspin,
    .forget = hc::sendspin::forget_pairings,
};

} // namespace

const hc::webserver::SendspinAccess &sendspin_web_access()
{
    return kSendspinWebAccess;
}
#endif

#if CONFIG_HC_AIRPLAY
void airplay_status(hc::ui::AirplayInfo &out)
{
    const hc::airplay::Status s = hc::airplay::status();
    switch (s.state) {
    case hc::airplay::State::Off:
        out.state = hc::ui::AirplayState::Off;
        break;
    case hc::airplay::State::Waiting:
        out.state = hc::ui::AirplayState::Waiting;
        break;
    case hc::airplay::State::Connected:
        out.state = hc::ui::AirplayState::Connected;
        break;
    case hc::airplay::State::Playing:
        out.state = hc::ui::AirplayState::Playing;
        break;
    }
    out.enabled = s.settings.enabled;
    std::snprintf(out.sender, sizeof(out.sender), "%s", s.sender);
    std::snprintf(out.client, sizeof(out.client), "%s", s.client);
    out.controls = s.controls;
}

void set_airplay(bool enabled)
{
    hc::airplay::Settings settings = hc::airplay::settings();
    settings.enabled = enabled;
    hc::airplay::set_settings(settings);
}

namespace {

const char *airplay_state_name(hc::airplay::State state)
{
    switch (state) {
    case hc::airplay::State::Off:
        return "off";
    case hc::airplay::State::Waiting:
        return "waiting";
    case hc::airplay::State::Connected:
        return "connected";
    case hc::airplay::State::Playing:
        return "playing";
    }
    return "off";
}

void airplay_web_status(hc::webserver::AirplayStatus &out)
{
    const hc::airplay::Status s = hc::airplay::status();
    out.state = airplay_state_name(s.state);
    out.enabled = s.settings.enabled;
    std::snprintf(out.sender, sizeof(out.sender), "%s", s.sender);
    std::snprintf(out.client, sizeof(out.client), "%s", s.client);
    out.controls = s.controls;
    std::snprintf(out.codec, sizeof(out.codec), "%s", s.codec);
    out.rate = s.rate;
    out.channels = s.channels;
}

const hc::webserver::AirplayAccess kAirplayWebAccess{
    .status = airplay_web_status,
    .set = set_airplay,
};

} // namespace

const hc::webserver::AirplayAccess &airplay_web_access()
{
    return kAirplayWebAccess;
}
#endif

const hc::webserver::PlayerAccess &web_access()
{
    return kWebAccess;
}

} // namespace ui_player

#endif
