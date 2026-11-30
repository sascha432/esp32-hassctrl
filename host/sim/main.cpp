// The Windows version of the UI (docs/architecture.md section 1): the screens of components/ui on
// LVGL's Windows driver, with sample data from components/sample_backend. Only the look: no network, no
// Home Assistant. tools/sim.py builds and starts it; `hc_sim --help` lists the options.

#include <Windows.h>
#include <timeapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <memory>

#include "dashboard.hpp"
#include "dashboard_file.hpp"
#include "hc/core/layout.hpp"
#include "hc/sample/sample_hass.hpp"
#include "hc/sample/stub_backend.hpp"
#include "hc/ui/bench.hpp"
#include "hc/ui/ui.hpp"
#include "lvgl.h"
#include "overlay.hpp"
#include "panel.hpp"
#include "png.hpp"
#include "rotation.hpp"
#include "settings.hpp"
#include "settings_pages.hpp"
#include "win32drv/win32drv.h"

namespace {

namespace ui = hc::ui;
namespace sample = hc::sample;
namespace core = hc::core;

struct Options {
    int width = 480;
    int height = 320;
    int zoom = 1;
    int scenario = 0;
    uint8_t rotation = 0;
    bool sensor = false;
    // the look of the board the size belongs to
    ui::Options ui;
    bool lux_set = false;
    float lux = 0.0f;
    bool motion = false;
    // docs/dashboard-sample/hass.yaml unless --dashboard names another
    std::string dashboard = HC_SOURCE_ROOT "/docs/dashboard-sample/hass.yaml";
    std::string page;
    std::string screenshot;
    uint32_t wait_ms = 1200;
    std::vector<std::string> steps;
    bool list = false;
};

struct Runtime {
    Options options;
    // no window on the screen and a clock that only moves when the script says so
    bool headless = false;
    bool quit = false;
    int exit_code = 0;
    int shot_number = 0;
    uint32_t title_tick = 0;
    char board[32] = "";
};

Runtime g;

constexpr uint32_t kStepMs = 10;

// ------------------------------------------------------------------------------- the clock

void update_title();
void handle_keys();

// Lets LVGL run for `ms`: timers, animations and the input devices. Headless this costs no real
// time; with a window it runs at the speed of the wall clock.
void pump(uint32_t ms)
{
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last = Clock::now();
    uint32_t done = 0;
    while (done < ms && !g.quit) {
        if (g.headless) {
            lv_tick_inc(kStepMs);
            done += kStepMs;
        } else {
            Sleep(5);
            const Clock::time_point now = Clock::now();
            const uint32_t elapsed =
                static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count());
            // keeps the sub-millisecond rest for the next round
            last += std::chrono::milliseconds(elapsed);
            lv_tick_inc(elapsed);
            done += elapsed;
        }
        lv_timer_handler();
        handle_keys();
        if (lv_win32_quit_signal) {
            g.quit = true;
        }
    }
    update_title();
}

// ------------------------------------------------------------------------------- pages

struct Page {
    const char *name;
    const char *description;
    void (*open)();
};

void close_settings()
{
    ui::settings::close();
}

// Settings with the pages below each other, so `<` leads back like it does on the device.
void open_chain(std::initializer_list<ui::settings::Page> pages)
{
    auto it = pages.begin();
    ui::settings::open(*it);
    for (++it; it != pages.end(); ++it) {
        ui::settings::push(*it);
    }
}

lv_obj_t *find_label(lv_obj_t *obj, const char *text, bool exact);

// Settings' page scrolled so the section `title` is at its top (a section below the screen's end),
// once the page is on the screen (Settings loads its screen with the next frame)
void scroll_to_section(const char *title)
{
    static const char *pending = nullptr;
    pending = title;
    lv_timer_t *timer = lv_timer_create(
        [](lv_timer_t *) {
            lv_obj_update_layout(lv_scr_act());
            lv_obj_t *label = find_label(lv_scr_act(), pending, true);
            if (label == nullptr) {
                return;
            }
            // the page's column: the first parent that scrolls (a card's name lies deeper in it)
            lv_obj_t *column = lv_obj_get_parent(label);
            while (column != nullptr && !lv_obj_has_flag(column, LV_OBJ_FLAG_SCROLLABLE)) {
                column = lv_obj_get_parent(column);
            }
            if (column != nullptr) {
                const lv_coord_t y = label->coords.y1 - column->coords.y1 + lv_obj_get_scroll_top(column);
                lv_obj_scroll_to_y(column, y - 8, LV_ANIM_OFF);
            }
        },
        300, nullptr);
    lv_timer_set_repeat_count(timer, 1);
}

// Settings, Sound with Music Assistant's section in `sample`, scrolled to it
void open_sound_music_assistant(sample::MusicAssistantSample state)
{
    sample::set_music_assistant(state);
    ui::settings::open(ui::settings::Page::Sound);
    scroll_to_section("Music Assistant");
}

// Settings, Sound with AirPlay's section in `sample`, scrolled to it
void open_sound_airplay(sample::AirplaySample state)
{
    sample::set_music_assistant(sample::MusicAssistantSample::Off);
    sample::set_airplay(state);
    ui::settings::open(ui::settings::Page::Sound);
    scroll_to_section("AirPlay");
}

const Page kPages[] = {
    {"dashboard", "the main page of the dashboard (the start screen with --dashboard none)",
     [] {
         close_settings();
         ui::dashboard::open_page(0);
     }},
    {"setup", "the first setup, welcome view", [] { ui::show_setup(); }},
    {"quick", "Settings, quick settings", [] { ui::settings::open(ui::settings::Page::Quick); }},
    {"wifi", "Settings, Wi-Fi", [] { ui::settings::open(ui::settings::Page::Wifi); }},
    {"network", "Settings, Wi-Fi, the first saved network",
     [] {
         char ssids[ui::kMaxSavedNetworks][ui::kSsidSize];
         const size_t count = sample::backend().saved_networks(ssids, ui::kMaxSavedNetworks, nullptr);
         ui::settings::open(ui::settings::Page::Wifi);
         ui::settings::push(ui::settings::Page::NetworkDetail, count > 0 ? ssids[0] : "", 0);
     }},
    {"add-network", "Settings, Wi-Fi, Add network (the scan list)",
     [] { open_chain({ui::settings::Page::Wifi, ui::settings::Page::AddNetwork}); }},
    {"password", "Settings, Wi-Fi, Add network, password of a listed network",
     [] {
         ui::settings::open(ui::settings::Page::Wifi);
         ui::settings::push(ui::settings::Page::AddNetwork);
         ui::settings::push(ui::settings::Page::Password, "Guest");
     }},
    {"password-other", "the same for 'Other network ...' (name and password)",
     [] {
         ui::settings::open(ui::settings::Page::Wifi);
         ui::settings::push(ui::settings::Page::AddNetwork);
         ui::settings::push(ui::settings::Page::Password, "");
     }},
    {"hotspot", "Settings, Hotspot", [] { ui::settings::open(ui::settings::Page::Hotspot); }},
    {"home-assistant", "Settings, Home Assistant", [] { ui::settings::open(ui::settings::Page::HomeAssistant); }},
    {"display", "Settings, Display", [] { ui::settings::open(ui::settings::Page::Display); }},
    {"sound", "Settings, Sound", [] { ui::settings::open(ui::settings::Page::Sound); }},
    {"camera", "Settings, Camera", [] { ui::settings::open(ui::settings::Page::Camera); }},
    {"camera-login", "Settings, Camera, its login",
     [] {
         ui::settings::open(ui::settings::Page::Camera);
         ui::settings::push(ui::settings::Page::CameraLogin);
     }},
    {"camera-preview", "Settings, Camera, Preview (the picture's box stays empty here)",
     [] {
         ui::settings::open(ui::settings::Page::Camera);
         ui::settings::push(ui::settings::Page::CameraPreview);
     }},
    {"alarm", "Settings, Alarm (the list)", [] { ui::settings::open(ui::settings::Page::Alarm); }},
    {"alarm-detail", "Settings, Alarm, the first alarm",
     [] {
         ui::settings::open(ui::settings::Page::Alarm);
         ui::settings::push(ui::settings::Page::AlarmDetail, nullptr, 0);
     }},
    {"ringing", "the alarm screen (the alarm rings now)", [] { ui::ring_alarm(); }},
    {"system", "Settings, System", [] { ui::settings::open(ui::settings::Page::System); }},
    {"files", "Settings, System, SD card: the folder music",
     [] {
         ui::settings::pages::select_file("music/Morning.mp3", 4'318'204, false);
         open_chain({ui::settings::Page::System, ui::settings::Page::Files});
     }},
    {"files-root", "Settings, System, SD card: the card's root",
     [] {
         ui::settings::pages::select_file("notes.txt", 312, false);
         open_chain({ui::settings::Page::System, ui::settings::Page::Files});
     }},
    {"file", "Settings, System, SD card, a recording (its page)",
     [] {
         ui::settings::pages::select_file("recordings/rec-2026-10-23-0812.wav", 160'044, false);
         open_chain({ui::settings::Page::System, ui::settings::Page::Files, ui::settings::Page::FileDetail});
     }},
    {"file-rename", "Settings, System, SD card, a recording, Rename / move",
     [] {
         ui::settings::pages::select_file("recordings/rec-2026-10-23-0812.wav", 160'044, false);
         open_chain({ui::settings::Page::System, ui::settings::Page::Files, ui::settings::Page::FileDetail});
         ui::settings::push(ui::settings::Page::FileName, nullptr, 1);
     }},
    {"player", "Settings, the player: an MP3 of the card plays (its folder queued)",
     [] {
         ui::settings::pages::select_file("music/Morning.mp3", 4'318'204, false);
         sample::backend().player_play_file("music/Morning.mp3");
         open_chain({ui::settings::Page::System, ui::settings::Page::Files, ui::settings::Page::Player});
     }},
    {"player-media", "Settings, the player: an album of the media library plays (tags and a cover)",
     [] {
         core::MediaList album;
         album.title = "Pelagial";
         for (const char *title : {"01 - Epipelagic.mp3", "02 - Mesopelagic Into the Uncanny.mp3",
                                   "03 - Bathyalpelagic I Impasses.mp3"}) {
             album.items.push_back({title, title, "audio/mpeg", false, true});
         }
         sample::backend().player_play_media(album, 1);
         open_chain({ui::settings::Page::Media, ui::settings::Page::Player});
     }},
    {"media", "a media tile's browser without a folder: Home Assistant and SD card",
     [] {
         ui::settings::pages::media_open("");
         ui::settings::open_alone(ui::settings::Page::Media, nullptr);
     }},
    {"media-hass", "a media tile's browser at My media of Home Assistant's library (wait 400 ms for it)",
     [] {
         ui::settings::pages::media_open("media-source://media_source");
         ui::settings::open_alone(ui::settings::Page::Media, nullptr);
     }},
    {"media-sd", "a media tile's browser at the SD card's music/",
     [] {
         ui::settings::pages::media_open("music");
         ui::settings::open_alone(ui::settings::Page::Media, nullptr);
     }},
    {"player-folder", "the player after the play button of music/Albums: its subfolders queued",
     [] {
         ui::settings::pages::media_open("music");
         sample::backend().player_play_folder("music/Albums", "Albums");
         ui::settings::open_alone(ui::settings::Page::Media, nullptr);
         ui::settings::push(ui::settings::Page::Player);
     }},
    {"player-ma", "Settings, the player: Music Assistant plays (its group, Switch group)",
     [] {
         sample::set_music_assistant(sample::MusicAssistantSample::Plays);
         ui::settings::open(ui::settings::Page::Player);
     }},
    {"player-ma-muted", "the same, Music Assistant muted the device (the volume card at the end)",
     [] {
         sample::set_music_assistant(sample::MusicAssistantSample::PlaysMuted);
         ui::settings::open(ui::settings::Page::Player);
         scroll_to_section("Volume");
     }},
    {"player-ma-ready", "Settings, the player: nothing plays, Music Assistant could",
     [] {
         sample::set_music_assistant(sample::MusicAssistantSample::Connected);
         ui::settings::open(ui::settings::Page::Player);
     }},
    {"player-airplay", "Settings, the player: an AirPlay sender plays (the chip, no seek)",
     [] {
         sample::set_music_assistant(sample::MusicAssistantSample::Off);
         sample::set_airplay(sample::AirplaySample::Plays);
         ui::settings::open(ui::settings::Page::Player);
     }},
    {"sound-airplay", "Settings, Sound at AirPlay's section: an iPhone plays",
     [] { open_sound_airplay(sample::AirplaySample::Plays); }},
    {"sound-airplay-waiting", "the same, on, no sender", [] { open_sound_airplay(sample::AirplaySample::Waiting); }},
    {"sound-airplay-off", "the same, AirPlay off", [] { open_sound_airplay(sample::AirplaySample::Off); }},
    {"sound-airplay-no-controls", "the same, a sender without a remote control",
     [] { open_sound_airplay(sample::AirplaySample::PlaysNoControls); }},
    {"sound-ma", "Settings, Sound at Music Assistant's section: connected",
     [] { open_sound_music_assistant(sample::MusicAssistantSample::Connected); }},
    {"sound-ma-off", "the same, Sendspin off", [] { open_sound_music_assistant(sample::MusicAssistantSample::Off); }},
    {"sound-ma-waiting", "the same, on, no Music Assistant yet",
     [] { open_sound_music_assistant(sample::MusicAssistantSample::Waiting); }},
    {"sound-ma-pairing", "the same, Music Assistant pairs (the code)",
     [] { open_sound_music_assistant(sample::MusicAssistantSample::Pairing); }},
    {"sound-ma-not-paired", "the same, a Music Assistant connected without pairing",
     [] { open_sound_music_assistant(sample::MusicAssistantSample::NotPaired); }},
    {"pairing", "the dashboard while Music Assistant pairs: the code in the alert strip",
     [] {
         sample::set_music_assistant(sample::MusicAssistantSample::Pairing);
         close_settings();
         ui::dashboard::open_page(0);
     }},
};

const Page *find_page(const char *name)
{
    for (const Page &page : kPages) {
        if (std::strcmp(page.name, name) == 0) {
            return &page;
        }
    }
    return nullptr;
}

// The page opens after the one before it is gone, like a tap would.
bool open_page(const char *name)
{
    const Page *page = find_page(name);
    if (page == nullptr) {
        std::fprintf(stderr, "unknown page '%s' (--list shows the pages)\n", name);
        return false;
    }
    if (ui::settings::is_open()) {
        close_settings();
        pump(300);
    }
    page->open();
    // the page is built in the next cycle, after its transition, and the first setup after its
    // timer: what a person sees a moment after the tap
    pump(800);
    return true;
}

// ------------------------------------------------------------------------------- input

// A label with this text on the screen, searching what lies on top first.
lv_obj_t *find_label(lv_obj_t *obj, const char *text, bool exact)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) {
        return nullptr;
    }
    if (lv_obj_check_type(obj, &lv_label_class)) {
        const char *shown = lv_label_get_text(obj);
        if (exact ? std::strcmp(shown, text) == 0 : std::strstr(shown, text) != nullptr) {
            return obj;
        }
    }
    // the last child is the one drawn on top
    for (int32_t i = static_cast<int32_t>(lv_obj_get_child_cnt(obj)) - 1; i >= 0; i--) {
        if (lv_obj_t *found = find_label(lv_obj_get_child(obj, static_cast<uint32_t>(i)), text, exact)) {
            return found;
        }
    }
    return nullptr;
}

// The center of a label with this text, scrolled into view first like a finger would.
bool find_text(const char *text, lv_point_t &center)
{
    // a dialog on lv_layer_top covers the page: what lies on top wins, then the exact text
    for (lv_obj_t *root : {lv_layer_sys(), lv_layer_top(), lv_scr_act()}) {
        for (bool exact : {true, false}) {
            if (lv_obj_t *label = find_label(root, text, exact)) {
                lv_obj_scroll_to_view_recursive(label, LV_ANIM_OFF);
                lv_obj_update_layout(label);
                lv_area_t area;
                lv_obj_get_coords(label, &area);
                center = {static_cast<lv_coord_t>((area.x1 + area.x2) / 2),
                          static_cast<lv_coord_t>((area.y1 + area.y2) / 2)};
                return true;
            }
        }
    }
    return false;
}

void finger(lv_coord_t x, lv_coord_t y, bool pressed)
{
    lv_win32_pointer_override(true, x, y, pressed);
}

// `after`: the pause after the tap. A page change takes a cycle to build and 200 ms to slide in;
// the next tap of a person usually comes later than that, a quick one earlier.
void tap(lv_coord_t x, lv_coord_t y, uint32_t after = 350)
{
    finger(x, y, false);
    pump(2 * LV_INDEV_DEF_READ_PERIOD);
    finger(x, y, true);
    pump(4 * LV_INDEV_DEF_READ_PERIOD);
    finger(x, y, false);
    pump(after);
    lv_win32_pointer_override(false, 0, 0, false);
}

// two taps 150 ms apart, inside the tiles' double-tap window (300 ms)
void double_tap(lv_coord_t x, lv_coord_t y)
{
    for (int i = 0; i < 2; i++) {
        finger(x, y, false);
        pump(2 * LV_INDEV_DEF_READ_PERIOD);
        finger(x, y, true);
        pump(2 * LV_INDEV_DEF_READ_PERIOD);
        finger(x, y, false);
        pump(i == 0 ? 2 * LV_INDEV_DEF_READ_PERIOD : 350);
    }
    lv_win32_pointer_override(false, 0, 0, false);
}

void swipe(lv_coord_t x1, lv_coord_t y1, lv_coord_t x2, lv_coord_t y2, uint32_t ms)
{
    finger(x1, y1, false);
    pump(2 * LV_INDEV_DEF_READ_PERIOD);
    finger(x1, y1, true);
    pump(2 * LV_INDEV_DEF_READ_PERIOD);
    const uint32_t steps = std::max<uint32_t>(ms / LV_INDEV_DEF_READ_PERIOD, 1);
    for (uint32_t i = 1; i <= steps; i++) {
        finger(static_cast<lv_coord_t>(x1 + (x2 - x1) * static_cast<int>(i) / static_cast<int>(steps)),
               static_cast<lv_coord_t>(y1 + (y2 - y1) * static_cast<int>(i) / static_cast<int>(steps)), true);
        pump(LV_INDEV_DEF_READ_PERIOD);
    }
    finger(x2, y2, false);
    pump(2 * LV_INDEV_DEF_READ_PERIOD);
    lv_win32_pointer_override(false, 0, 0, false);
}

// A finger that stays down between steps, for what tap and swipe cannot say: a second tap that
// is lifted late, a press held while a panel opens (tools/test_gestures.py). `down`, then waits
// and moves, then `up`; each of them lasts one read of the pointer.
lv_point_t g_finger{};

void finger_down(lv_coord_t x, lv_coord_t y)
{
    g_finger = {x, y};
    finger(x, y, true);
    pump(LV_INDEV_DEF_READ_PERIOD);
}

void finger_move(lv_coord_t x, lv_coord_t y, uint32_t ms)
{
    const lv_point_t from = g_finger;
    const int steps = static_cast<int>(std::max<uint32_t>(ms / LV_INDEV_DEF_READ_PERIOD, 1));
    for (int i = 1; i <= steps; i++) {
        g_finger = {static_cast<lv_coord_t>(from.x + (x - from.x) * i / steps),
                    static_cast<lv_coord_t>(from.y + (y - from.y) * i / steps)};
        finger(g_finger.x, g_finger.y, true);
        pump(LV_INDEV_DEF_READ_PERIOD);
    }
}

void finger_up()
{
    finger(g_finger.x, g_finger.y, false);
    pump(LV_INDEV_DEF_READ_PERIOD);
    lv_win32_pointer_override(false, 0, 0, false);
}

// ------------------------------------------------------------------------------- screenshot

bool screenshot(const std::string &path)
{
    lv_coord_t width = 0;
    lv_coord_t height = 0;
    const lv_color_t *frame = lv_win32_framebuffer(&width, &height);
    // what LVGL has not drawn yet (a change in the last tick) is drawn first
    lv_refr_now(nullptr);
    if (!sim::write_png(path.c_str(), frame, width, height)) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        g.exit_code = 3;
        return false;
    }
    std::printf("[sim] %s (%dx%d)\n", path.c_str(), width, height);
    std::fflush(stdout);
    return true;
}

// ------------------------------------------------------------------------------- keys and title

void select_scenario(int index)
{
    const int count = static_cast<int>(sample::scenario_count());
    sample::start_scenario(static_cast<size_t>((index % count + count) % count));
    // a boot with no network saved opens the first setup; the others start from the dashboard. (The
    // UI has no way to undo a first setup that is open: "Next" there leads on.)
    ui::settings::close();
    ui::WifiInfo wifi{};
    sample::backend().wifi_info(wifi);
    if (!wifi.has_networks) {
        ui::show_setup();
    }
    update_title();
}

void handle_keys()
{
    for (int key = lv_win32_pop_key(); key != 0; key = lv_win32_pop_key()) {
        const bool shift = (key & 0x100) != 0;
        key &= 0xff;
        if (key == 'R') {
            ui::rotation::rotate_clockwise();
        } else if (key == 'S') {
            select_scenario(static_cast<int>(sample::current_scenario()) + (shift ? -1 : 1));
        } else if (key >= '1' && key <= '9') {
            select_scenario(key - '1');
        } else if (key == VK_F12) {
            screenshot("hc_sim_" + std::to_string(++g.shot_number) + ".png");
        } else if (key == 'Q' || key == VK_ESCAPE) {
            g.quit = true;
        }
    }
}

void update_title()
{
    const uint32_t now = lv_tick_get();
    if (lv_tick_elaps(g.title_tick) < 250 && g.title_tick != 0) {
        return;
    }
    g.title_tick = now | 1;
    char title[256];
    std::snprintf(title, sizeof(title),
                  "hassctrl sim | %s %dx%d x%d | %s (%u of %u) | backlight %u %% | R rotate, S scenario, 1-9, F12 shot, Q quit",
                  g.board, static_cast<int>(lv_disp_get_hor_res(nullptr)), static_cast<int>(lv_disp_get_ver_res(nullptr)),
                  g.options.zoom, sample::scenario_info(sample::current_scenario()).name,
                  static_cast<unsigned>(sample::current_scenario() + 1), static_cast<unsigned>(sample::scenario_count()),
                  sample::backlight_percent());
    lv_win32_set_title(title);
}

// ------------------------------------------------------------------------------- script

std::vector<std::string> split(const std::string &text, char separator)
{
    std::vector<std::string> parts;
    size_t start = 0;
    for (size_t i = 0; i <= text.size(); i++) {
        if (i == text.size() || text[i] == separator) {
            parts.push_back(text.substr(start, i - start));
            start = i + 1;
        }
    }
    return parts;
}

bool numbers(const std::string &text, size_t count, int *out)
{
    const std::vector<std::string> parts = split(text, ',');
    if (parts.size() < count) {
        return false;
    }
    for (size_t i = 0; i < parts.size() && i < count + 1; i++) {
        char *end = nullptr;
        out[i] = static_cast<int>(std::strtol(parts[i].c_str(), &end, 10));
        if (end == parts[i].c_str() || *end != 0) {
            return false;
        }
    }
    return true;
}

// The rendering benchmark (hc/ui/bench.hpp) on the dashboard that is shown, its lines on stdout:
// checks the scenes; the times are the PC's (docs/benchmark.md).
bool run_bench()
{
    static bool done = false;
    done = false;
    const ui::bench::Hooks hooks{
        .now_us =
            [] {
                using Clock = std::chrono::steady_clock;
                static const Clock::time_point start = Clock::now();
                return static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
            },
        .touch = [](int16_t x, int16_t y, bool pressed) { lv_win32_pointer_override(true, x, y, pressed); },
        .memory = nullptr,
        .line = [](const char *text) { std::printf("%s\n", text); },
        .done =
            [] {
                done = true;
                lv_win32_pointer_override(false, 0, 0, false);
            },
    };
    if (!ui::bench::start(lv_disp_get_default(), hooks, "\"board\":\"sim\"")) {
        std::fprintf(stderr, "bench: no dashboard shown\n");
        return false;
    }
    for (int i = 0; i < 6000 && !done && !g.quit; i++) {
        pump(kStepMs * 2);
    }
    return done;
}

bool run_step(const std::string &step)
{
    const size_t space = step.find(' ');
    const std::string verb = step.substr(0, space);
    const std::string argument = space == std::string::npos ? "" : step.substr(space + 1);
    int n[5] = {0, 0, 0, 0, 0};

    if (verb == "wait") {
        pump(static_cast<uint32_t>(std::atoi(argument.c_str())));
    } else if (verb == "page") {
        return open_page(argument.c_str());
    } else if (verb == "scenario") {
        const int index = sample::find_scenario(argument.c_str());
        if (index < 0) {
            std::fprintf(stderr, "unknown scenario '%s' (--list shows them)\n", argument.c_str());
            return false;
        }
        select_scenario(index);
        pump(800); // the first setup opens in the timer after it
    } else if (verb == "alert") {
        // an event message in the alert strip, as a stream or the edit mode sends it
        ui::overlay::show((LV_SYMBOL_WARNING "  " + argument).c_str());
    } else if (verb == "info") {
        // a progress message that stays, as the camera view shows "Loading stream ..."
        ui::overlay::show((LV_SYMBOL_REFRESH "  " + argument).c_str(), ui::theme::kTextValue, 0);
    } else if (verb == "stream" && argument == "login") {
        sample::set_stream_login(true);
    } else if (verb == "stream") {
        if (argument != "up" && argument != "down") {
            std::fprintf(stderr, "stream needs up or down\n");
            return false;
        }
        sample::set_stream_server(argument == "up");
    } else if (verb == "forecast") {
        if (argument == "ok") {
            sample::set_forecast_mode(sample::ForecastMode::Ok);
        } else if (argument == "loading") {
            sample::set_forecast_mode(sample::ForecastMode::Loading);
        } else if (argument == "error") {
            sample::set_forecast_mode(sample::ForecastMode::Error);
        } else {
            std::fprintf(stderr, "forecast needs ok, loading or error\n");
            return false;
        }
    } else if (verb == "rotate") {
        ui::rotation::rotate_clockwise();
    } else if (verb == "bench") {
        return run_bench();
    } else if (verb == "shot") {
        pump(g.options.wait_ms);
        return screenshot(argument);
    } else if (verb == "tap") {
        lv_point_t at;
        uint32_t after = 350;
        if (numbers(argument, 2, n) && std::strchr(argument.c_str(), ',') != nullptr) {
            at = {static_cast<lv_coord_t>(n[0]), static_cast<lv_coord_t>(n[1])};
            if (split(argument, ',').size() > 2) {
                after = static_cast<uint32_t>(n[2]);
            }
        } else if (!find_text(argument.c_str(), at)) {
            std::fprintf(stderr, "tap: no label '%s' on the screen\n", argument.c_str());
            return false;
        }
        tap(at.x, at.y, after);
    } else if (verb == "doubletap") {
        if (!numbers(argument, 2, n)) {
            std::fprintf(stderr, "doubletap needs x,y\n");
            return false;
        }
        double_tap(static_cast<lv_coord_t>(n[0]), static_cast<lv_coord_t>(n[1]));
    } else if (verb == "swipe") {
        if (!numbers(argument, 4, n)) {
            std::fprintf(stderr, "swipe needs x1,y1,x2,y2[,ms]\n");
            return false;
        }
        swipe(static_cast<lv_coord_t>(n[0]), static_cast<lv_coord_t>(n[1]), static_cast<lv_coord_t>(n[2]),
              static_cast<lv_coord_t>(n[3]), split(argument, ',').size() > 4 ? static_cast<uint32_t>(n[4]) : 300);
    } else if (verb == "down" || verb == "move") {
        lv_point_t at;
        if (numbers(argument, 2, n) && std::strchr(argument.c_str(), ',') != nullptr) {
            at = {static_cast<lv_coord_t>(n[0]), static_cast<lv_coord_t>(n[1])};
        } else if (!find_text(argument.c_str(), at)) {
            std::fprintf(stderr, "%s: no label '%s' on the screen\n", verb.c_str(), argument.c_str());
            return false;
        }
        if (verb == "down") {
            finger_down(at.x, at.y);
        } else {
            finger_move(at.x, at.y, split(argument, ',').size() > 2 ? static_cast<uint32_t>(n[2]) : 150);
        }
    } else if (verb == "up") {
        finger_up();
    } else if (verb == "back") {
        // what the back button of a panel does
        ui::panel::back();
        pump(2 * LV_INDEV_DEF_READ_PERIOD);
    } else if (verb == "see" || verb == "where") {
        // what a test checks or asks: a label with this text is on the screen; where its center is
        lv_point_t at;
        if (!find_text(argument.c_str(), at)) {
            std::fprintf(stderr, "%s: no label '%s' on the screen\n", verb.c_str(), argument.c_str());
            return false;
        }
        if (verb == "where") {
            std::printf("[sim] where %s: %d,%d\n", argument.c_str(), static_cast<int>(at.x), static_cast<int>(at.y));
        }
    } else {
        std::fprintf(stderr, "unknown step '%s' (--help lists them)\n", step.c_str());
        return false;
    }
    return true;
}

// ------------------------------------------------------------------------------- command line

void usage()
{
    std::puts(
        "hassctrl simulator: the screens on the PC, with sample data (docs/architecture.md section 1)\n"
        "\n"
        "  --size WxH|name      window size at rotation 0: 480x320 (default), 320x480, 640x480, 480x800;\n"
        "                       or wt32, jc3248, vga, p4 (p4 and 480x800: pages\n"
        "                       slide, panels are dialogs, large fonts, like on the JC4880P443C)\n"
        "  --zoom N             every display pixel as N x N window pixels (default 1)\n"
        "  --dashboard FILE     the hass.yaml to show (default docs/dashboard-sample/hass.yaml); the\n"
        "                       .yaml files below its folder are its includes. `none`: no dashboard,\n"
        "                       the start screen stays\n"
        "  --scenario NAME      the sample state to start in (--list)\n"
        "  --page NAME          open this page after the start (--list)\n"
        "  --rotation 0-3       start in this rotation (LVGL's steps, counterclockwise)\n"
        "  --sensor             behave as a board with an orientation sensor (Rotate locks it)\n"
        "  --lux N              a light sensor with N lux in the room\n"
        "  --motion             a motion sensor that sees no motion (Settings, Wake on motion)\n"
        "  --do STEP            a scripted step, repeatable, run in order after the start:\n"
        "                         page NAME | scenario NAME | rotate | wait MS | shot FILE\n"
        "                         bench (the rendering benchmark, docs/benchmark.md; its lines on stdout)\n"
        "                         alert TEXT (an event message in the alert strip, 5 s)\n"
        "                         info TEXT (a progress message in the alert strip that stays)\n"
        "                         stream down|up (the stream's server ends and refuses streams, or answers again)\n"
        "                         stream login (the stream's server answers 401, also for a tile's first frame)\n"
        "                         forecast ok|loading|error (how the next forecast subscription answers)\n"
        "                         tap TEXT (a label on the screen) | tap X,Y[,MS] (MS: the pause after it, default 350)\n"
        "                         doubletap X,Y | swipe X1,Y1,X2,Y2[,MS]\n"
        "                         down TEXT | down X,Y | move TEXT | move X,Y[,MS] | up (a finger that stays\n"
        "                         down between the steps; each lasts one read of the pointer, 30 ms)\n"
        "                         back (the panel's back button) | see TEXT (fails without a label with this text)\n"
        "                         where TEXT (prints the center of the label)\n"
        "  --screenshot FILE    run the steps, wait, write the frame as a PNG and exit, without a window\n"
        "  --wait MS            settle time before a screenshot (default 1200)\n"
        "  --time EPOCH         the clock starts at this time (seconds) instead of the computer's\n"
        "  --action-ms MS       an action changes the sample state this long after the tap (default 400)\n"
        "  --list               scenarios, pages and keys\n"
        "\n"
        "In the window: R rotate, S / Shift+S next / previous scenario, 1-9 a scenario, F12 screenshot, Q quit.\n"
        "The mouse is the finger. Without a window (--screenshot) time only moves when a step waits, so\n"
        "'--wait 11000' costs nothing.");
}

void list()
{
    std::puts("scenarios (--scenario, key S or 1-9):");
    for (size_t i = 0; i < sample::scenario_count(); i++) {
        std::printf("  %-18s %s\n", sample::scenario_info(i).name, sample::scenario_info(i).description);
    }
    std::puts("\npages (--page, step 'page'):");
    for (const Page &page : kPages) {
        std::printf("  %-18s %s\n", page.name, page.description);
    }
}

bool parse_size(const char *text, Options &o, char *board, size_t board_size)
{
    struct Preset {
        const char *name;
        int w, h;
        const char *board;
        // what board::Info says for the board (ui_slide_pages, ui_panel_dialogs)
        ui::Options ui;
    };
    static const Preset presets[] = {
        {"wt32", 480, 320, "WT32-SC01", {}},
        {"jc3248", 320, 480, "JC3248W535", {}},
        {"vga", 640, 480, "640x480 panel", {}},
        {"p4", 480, 800, "JC4880P443C", {.slide_pages = true, .panel_dialogs = true, .large_fonts = true, .tile_gap = 7}},
    };
    for (const Preset &p : presets) {
        if (std::strcmp(p.name, text) == 0) {
            o.width = p.w;
            o.height = p.h;
            o.ui = p.ui;
            std::snprintf(board, board_size, "%s", p.board);
            return true;
        }
    }
    int w = 0;
    int h = 0;
    if (std::sscanf(text, "%dx%d", &w, &h) != 2 || w < 100 || h < 100 || w > 2000 || h > 2000) {
        return false;
    }
    o.width = w;
    o.height = h;
    for (const Preset &p : presets) {
        if ((p.w == w && p.h == h) || (p.w == h && p.h == w)) {
            o.ui = p.ui;
            std::snprintf(board, board_size, "%s", p.board);
            return true;
        }
    }
    std::snprintf(board, board_size, "Sim %dx%d", w, h);
    return true;
}

bool parse(int argc, char **argv, Options &o)
{
    std::snprintf(g.board, sizeof(g.board), "WT32-SC01");
    for (int i = 1; i < argc; i++) {
        const std::string arg = argv[i];
        auto value = [&]() -> const char * {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", arg.c_str());
                return nullptr;
            }
            return argv[++i];
        };
        const char *v = nullptr;
        if (arg == "--help" || arg == "-h") {
            usage();
            std::exit(0);
        } else if (arg == "--list") {
            o.list = true;
        } else if (arg == "--sensor") {
            o.sensor = true;
        } else if (arg == "--size") {
            if ((v = value()) == nullptr || !parse_size(v, o, g.board, sizeof(g.board))) {
                std::fprintf(stderr, "bad --size\n");
                return false;
            }
        } else if (arg == "--zoom") {
            if ((v = value()) == nullptr || (o.zoom = std::atoi(v)) < 1 || o.zoom > 8) {
                std::fprintf(stderr, "--zoom is 1 to 8\n");
                return false;
            }
        } else if (arg == "--scenario") {
            if ((v = value()) == nullptr || (o.scenario = sample::find_scenario(v)) < 0) {
                std::fprintf(stderr, "unknown scenario (--list)\n");
                return false;
            }
        } else if (arg == "--dashboard") {
            if ((v = value()) == nullptr) {
                return false;
            }
            o.dashboard = v;
        } else if (arg == "--page") {
            if ((v = value()) == nullptr) {
                return false;
            }
            o.page = v;
        } else if (arg == "--rotation") {
            if ((v = value()) == nullptr || std::atoi(v) < 0 || std::atoi(v) > 3) {
                std::fprintf(stderr, "--rotation is 0 to 3\n");
                return false;
            }
            o.rotation = static_cast<uint8_t>(std::atoi(v));
        } else if (arg == "--motion") {
            o.motion = true;
        } else if (arg == "--lux") {
            if ((v = value()) == nullptr) {
                return false;
            }
            o.lux_set = true;
            o.lux = static_cast<float>(std::atof(v));
        } else if (arg == "--do") {
            if ((v = value()) == nullptr) {
                return false;
            }
            o.steps.push_back(v);
        } else if (arg == "--screenshot") {
            if ((v = value()) == nullptr) {
                return false;
            }
            o.screenshot = v;
        } else if (arg == "--action-ms") {
            if ((v = value()) == nullptr) {
                return false;
            }
            sample::set_action_ms(static_cast<uint32_t>(std::atoi(v)));
        } else if (arg == "--wait") {
            if ((v = value()) == nullptr) {
                return false;
            }
            o.wait_ms = static_cast<uint32_t>(std::atoi(v));
        } else if (arg == "--time") {
            if ((v = value()) == nullptr) {
                return false;
            }
            sample::set_start_time(std::atoll(v));
        } else {
            std::fprintf(stderr, "unknown option %s (--help)\n", arg.c_str());
            return false;
        }
    }
    return true;
}

void log_to_console(const char *text)
{
    std::fputs(text, stderr);
    std::fflush(stderr);
}

} // namespace

int main(int argc, char **argv)
{
    Options &o = g.options;
    if (!parse(argc, argv, o)) {
        return 1;
    }
    if (o.list) {
        list();
        return 0;
    }
    g.headless = !o.screenshot.empty();

    // one display pixel is one window pixel, whatever the scaling of the desktop
    SetProcessDPIAware();
    // Sleep() in steps of 1 ms, not 15: smooth animations in the window
    timeBeginPeriod(1);

    lv_init();
    lv_log_register_print_cb(log_to_console);
    if (!lv_win32_init(GetModuleHandleW(nullptr), g.headless ? SW_HIDE : SW_SHOWNORMAL,
                       static_cast<lv_coord_t>(o.width), static_cast<lv_coord_t>(o.height), o.zoom)) {
        std::fprintf(stderr, "the window could not be created\n");
        return 1;
    }

    // read like the web UI's import; the dashboard screens take the layout from here
    if (o.dashboard != "none") {
        auto layout = std::make_shared<hc::core::Layout>();
        std::string error;
        if (!sim::load_dashboard(o.dashboard, *layout, error)) {
            std::fprintf(stderr, "%s: %s\n", o.dashboard.c_str(), error.c_str());
            return 2;
        }
        std::printf("[sim] dashboard %s: %u pages, %u tiles\n", o.dashboard.c_str(),
                    static_cast<unsigned>(layout->pages.size()), static_cast<unsigned>(layout->tiles.size()));
        sample::set_dashboard(std::move(layout));
    }

    sample::set_board(g.board);
    sample::set_rotation(o.rotation);
    if (o.lux_set) {
        sample::set_ambient_light(true, o.lux);
    }
    sample::set_motion_sensor(o.motion);
    sample::start_scenario(static_cast<size_t>(o.scenario));

    ui::start(lv_disp_get_default(), sample::backend(), o.sensor, o.ui);
    // the boot: the first setup opens in the timer that follows
    pump(800);

    bool ok = true;
    if (!o.page.empty()) {
        ok = open_page(o.page.c_str());
    }
    for (size_t i = 0; ok && i < o.steps.size(); i++) {
        ok = run_step(o.steps[i]);
    }
    if (!ok) {
        return 2;
    }
    if (g.headless) {
        pump(o.wait_ms);
        return screenshot(o.screenshot) ? g.exit_code : 3;
    }
    while (!g.quit) {
        pump(50);
    }
    return g.exit_code;
}
