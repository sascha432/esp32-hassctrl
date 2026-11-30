// Settings, Sound (docs/ui/lvgl/lvgl-settings.md section 3, Sound): only with an audio output or a vibration
// motor (sound::page_available()). The volume is also on quick settings (volume_card()). The
// Music Assistant section only with Sendspin (Backend::sendspin_info), the Microphone section only
// with one (Backend::mic_settings), its meter only while the page shows.

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "settings.hpp"
#include "settings_pages.hpp"
#include "sound.hpp"
#include "theme.hpp"

namespace hc::ui::settings::pages {

namespace {

namespace t = theme;

SoundSettings sound_settings()
{
    SoundSettings s{};
    backend().sound_settings(s);
    return s;
}

void store(const SoundSettings &s)
{
    backend().set_sound_settings(s);
    sound::settings_changed();
}

void touch_switch(lv_obj_t *parent, const char *name, bool on, lv_event_cb_t callback)
{
    lv_obj_t *row = t::row(parent, name, "", false, nullptr);
    t::toggle(row, on, callback);
}

// ------------------------------------------------------------------------------- microphone

// The meter from -60 dBFS to full scale; the mark at the ALC's lower level (es8311.cpp,
// kAlcMinLevel), where speech should be; above -6 dBFS it is close to clipping.
constexpr int32_t kMeterFloorDbfs = -60;
constexpr int32_t kMeterTargetDbfs = -18;
constexpr float kMeterHotDbfs = -6.0f;
constexpr uint32_t kMeterMs = 100;
// a peak falls back this much per update, so a short sound stays readable
constexpr float kMeterFallDb = 3.0f;

// "Volume is 0" stays on the record button this long after a tap that could not record, and what
// saving did on the save button
constexpr uint32_t kRecordRefusedMs = 2000;

struct Mic {
    lv_obj_t *gain_card = nullptr;
    lv_obj_t *gain_slider = nullptr;
    lv_obj_t *bar = nullptr;
    lv_obj_t *value = nullptr;
    lv_obj_t *record = nullptr;
    lv_timer_t *timer = nullptr;
    float shown = kMeterFloorDbfs;
    // when a tap on Record was refused, 0: not
    uint32_t refused_at = 0;
#if CONFIG_HC_SDCARD
    lv_obj_t *save = nullptr;
    // when the recording was saved (or could not be), 0: not yet
    uint32_t saved_at = 0;
    MicSaved saved = MicSaved::Saved;
#endif
};

Mic g_mic;

MicSettings mic_settings()
{
    MicSettings m{};
    backend().mic_settings(m);
    return m;
}

// the fixed gain counts only without Auto gain: the slider greyed out and without touches then
void show_gain(bool auto_gain)
{
    if (auto_gain) {
        lv_obj_add_state(g_mic.gain_slider, LV_STATE_DISABLED);
        lv_obj_set_style_opa(g_mic.gain_card, LV_OPA_40, 0);
    } else {
        lv_obj_clear_state(g_mic.gain_slider, LV_STATE_DISABLED);
        lv_obj_set_style_opa(g_mic.gain_card, LV_OPA_COVER, 0);
    }
}

// the record button's text and whether it takes a tap, from the recording's state
void record_update()
{
    if (g_mic.record == nullptr) {
        return;
    }
    uint32_t remaining_ms = 0;
    const MicRecording state = backend().mic_recording(remaining_ms);
    char text[24];
    if (state == MicRecording::Recording) {
        std::snprintf(text, sizeof(text), "Stop (%u s)", static_cast<unsigned>((remaining_ms + 999) / 1000));
    } else if (state == MicRecording::Playing) {
        std::snprintf(text, sizeof(text), "Playing...");
    } else if (g_mic.refused_at != 0 && lv_tick_elaps(g_mic.refused_at) < kRecordRefusedMs) {
        std::snprintf(text, sizeof(text), "Volume is 0");
    } else {
        g_mic.refused_at = 0;
        std::snprintf(text, sizeof(text), "Record");
    }
    lv_label_set_text(lv_obj_get_child(g_mic.record, 0), text);
    if (state == MicRecording::Playing) {
        lv_obj_add_state(g_mic.record, LV_STATE_DISABLED);
    } else {
        lv_obj_clear_state(g_mic.record, LV_STATE_DISABLED);
    }
#if CONFIG_HC_SDCARD
    if (g_mic.save == nullptr) {
        return;
    }
    const char *save_text = "Save";
    if (g_mic.saved_at != 0 && lv_tick_elaps(g_mic.saved_at) < kRecordRefusedMs) {
        save_text = g_mic.saved == MicSaved::Saved         ? "Saved"
                    : g_mic.saved == MicSaved::NoRecording ? "Record first"
                    : g_mic.saved == MicSaved::NoCard      ? "No SD card"
                                                           : "Save failed";
    } else {
        g_mic.saved_at = 0;
    }
    lv_label_set_text(lv_obj_get_child(g_mic.save, 0), save_text);
    if (state != MicRecording::Idle) {
        lv_obj_add_state(g_mic.save, LV_STATE_DISABLED);
    } else {
        lv_obj_clear_state(g_mic.save, LV_STATE_DISABLED);
    }
#endif
}

#if CONFIG_HC_SDCARD
// writes up to 160 KB in the LVGL task: a few hundred milliseconds at most on a card (measured in
// docs/architecture.md section 9.3)
void on_save(lv_event_t *)
{
    g_mic.saved = backend().mic_save();
    g_mic.saved_at = std::max<uint32_t>(1, lv_tick_get());
    record_update();
}
#endif

void on_record(lv_event_t *)
{
    uint32_t remaining_ms = 0;
    const MicRecording state = backend().mic_recording(remaining_ms);
    if (state == MicRecording::Recording) {
        backend().mic_record(false);
    } else if (state == MicRecording::Idle && !backend().mic_record(true)) {
        g_mic.refused_at = std::max<uint32_t>(1, lv_tick_get());
    }
    record_update();
}

void meter_update(lv_timer_t *)
{
    float dbfs = kMeterFloorDbfs;
    const bool heard = backend().mic_level(dbfs);
    g_mic.shown = std::max({heard ? dbfs : static_cast<float>(kMeterFloorDbfs), g_mic.shown - kMeterFallDb,
                            static_cast<float>(kMeterFloorDbfs)});
    lv_bar_set_value(g_mic.bar, static_cast<int32_t>(g_mic.shown), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(g_mic.bar, t::color(g_mic.shown > kMeterHotDbfs ? t::kAlert : t::kAccent),
                              LV_PART_INDICATOR);
    char text[16];
    if (g_mic.shown <= kMeterFloorDbfs) {
        std::snprintf(text, sizeof(text), "-");
    } else {
        std::snprintf(text, sizeof(text), "%d dBFS", static_cast<int>(g_mic.shown));
    }
    lv_label_set_text(g_mic.value, text);
    record_update();
}

// the level of the last moments, with a mark where speech should be
void meter_card(lv_obj_t *parent)
{
    lv_obj_t *card = t::plain(parent);
    lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(card, t::color(t::kCard), 0);
    lv_obj_set_style_radius(card, t::radius(), 0);
    lv_obj_set_style_pad_hor(card, t::dim(12), 0);
    lv_obj_set_style_pad_ver(card, t::dim(10), 0);
    lv_obj_set_style_pad_row(card, t::dim(8), 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *head = t::plain(card);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    t::label(head, "Level", t::font_medium(), t::kText);
    g_mic.value = t::label(head, "-", t::font_normal(), t::kTextValue);

    g_mic.bar = lv_bar_create(card);
    lv_obj_set_size(g_mic.bar, lv_pct(100), t::dim(10));
    lv_bar_set_range(g_mic.bar, kMeterFloorDbfs, 0);
    lv_bar_set_value(g_mic.bar, kMeterFloorDbfs, LV_ANIM_OFF);
    lv_obj_set_style_radius(g_mic.bar, t::dim(5), 0);
    lv_obj_set_style_radius(g_mic.bar, t::dim(5), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(g_mic.bar, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(g_mic.bar, t::color(t::kBorder), 0);
    lv_obj_set_style_bg_opa(g_mic.bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(g_mic.bar, t::color(t::kAccent), LV_PART_INDICATOR);
    lv_obj_t *mark = t::plain(g_mic.bar);
    lv_obj_set_size(mark, t::dim(2), lv_pct(100));
    lv_obj_set_x(mark, lv_pct((kMeterTargetDbfs - kMeterFloorDbfs) * 100 / -kMeterFloorDbfs));
    lv_obj_set_style_bg_opa(mark, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(mark, t::color(t::kText), 0);
}

void mic_section(lv_obj_t *col)
{
    MicSettings m{};
    if (backend().mic_settings == nullptr || !backend().mic_settings(m)) {
        return;
    }
    section(col, "Microphone");
    meter_card(col);
    if (backend().mic_record != nullptr) {
        lv_obj_t *buttons = button_row(col);
        g_mic.record = t::button(buttons, "Record", on_record);
#if CONFIG_HC_SDCARD
        if (backend().mic_save != nullptr) {
            g_mic.save = t::button(buttons, "Save", on_save);
        }
#endif
    }
    g_mic.gain_slider = slider_card(
        col, "Gain", 0, kMicMaxGainDb, m.gain_db,
        [](lv_event_t *event) {
            MicSettings changed = mic_settings();
            changed.gain_db = static_cast<uint8_t>(lv_slider_get_value(lv_event_get_target(event)));
            backend().set_mic_settings(changed);
        },
        [](int32_t value, char *out, size_t size) { std::snprintf(out, size, "%d dB", static_cast<int>(value)); });
    // slider, track, card
    g_mic.gain_card = lv_obj_get_parent(lv_obj_get_parent(g_mic.gain_slider));
    show_gain(m.auto_gain);
    touch_switch(col, "Auto gain", m.auto_gain, [](lv_event_t *event) {
        MicSettings changed = mic_settings();
        changed.auto_gain = lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
        backend().set_mic_settings(changed);
        show_gain(changed.auto_gain);
    });
    text_block(col, "Auto gain keeps a voice at the mark whatever its distance. Without it the gain stays "
                    "where it is set, and the level follows the room. Record takes up to 5 s and plays them "
                    "right after, at this volume."
#if CONFIG_HC_SDCARD
                    " Save keeps the last one as a WAV file on the SD card, in recordings."
#endif
    );

    // the samples are read only while the meter shows
    g_mic.shown = kMeterFloorDbfs;
    backend().mic_listen(true);
    g_mic.timer = lv_timer_create(meter_update, kMeterMs, nullptr);
    lv_obj_add_event_cb(
        col,
        [](lv_event_t *) {
            lv_timer_del(g_mic.timer);
            backend().mic_listen(false);
            // a recording ends with the page; one that plays plays on
            if (backend().mic_record_cancel != nullptr) {
                backend().mic_record_cancel();
            }
            g_mic = {};
        },
        LV_EVENT_DELETE, nullptr);
}

#if CONFIG_HC_SENDSPIN || CONFIG_HC_AIRPLAY
// ------------------------------------------------------------- the sections of other players

void set_visible(lv_obj_t *obj, bool visible)
{
    if (visible) {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

void set_switch(lv_obj_t *sw, bool on)
{
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    } else {
        lv_obj_clear_state(sw, LV_STATE_CHECKED);
    }
}

void row_text(lv_obj_t *row, const char *text, uint32_t color)
{
    lv_obj_t *value = t::row_value(row);
    t::line_text(value, text);
    lv_obj_set_style_text_color(value, t::color(color), 0);
}
#endif

#if CONFIG_HC_SENDSPIN
// ------------------------------------------------------------------------- Music Assistant

// what the section shows follows the player's state, checked this often
constexpr uint32_t kSendspinMs = 1000;

struct Sendspin {
    lv_obj_t *enabled = nullptr;
    lv_obj_t *unpaired_row = nullptr;
    lv_obj_t *unpaired = nullptr;
    lv_obj_t *server_row = nullptr;
    lv_obj_t *group_row = nullptr;
    lv_obj_t *delay_row = nullptr;
    lv_obj_t *buttons = nullptr;
    lv_obj_t *text = nullptr;
    lv_timer_t *timer = nullptr;
    char device[24] = {};
    // what the rows show, so they change only when it does
    SendspinInfo shown{};
    bool first = true;
};

Sendspin g_ss;

// The rows of the state: off only the switch; on the unpaired switch, the server (or the code
// while Music Assistant pairs: the alert strip, which shows it on the dashboard, is not seen in
// Settings), with a server the group, the delay and Forget pairings.
bool same(const SendspinInfo &a, const SendspinInfo &b)
{
    return a.state == b.state && a.enabled == b.enabled && a.unpaired == b.unpaired && a.delay_ms == b.delay_ms &&
           std::strcmp(a.server, b.server) == 0 && std::strcmp(a.group, b.group) == 0 &&
           std::strcmp(a.pairing_code, b.pairing_code) == 0;
}

void sendspin_show(const SendspinInfo &s)
{
    if (!g_ss.first && same(s, g_ss.shown)) {
        return;
    }
    g_ss.first = false;
    g_ss.shown = s;
    const bool on = s.enabled;
    const bool connected = s.state == SendspinState::Connected;
    set_switch(g_ss.enabled, on);
    set_switch(g_ss.unpaired, s.unpaired);
    set_visible(g_ss.unpaired_row, on);
    set_visible(g_ss.server_row, on);
    set_visible(g_ss.group_row, connected);
    set_visible(g_ss.delay_row, connected);
    set_visible(g_ss.buttons, on);

    char value[96];
    uint32_t color = t::kTextValue;
    char text[320];
    uint32_t text_color = t::kTextValue;
    switch (s.state) {
    case SendspinState::Off:
        std::snprintf(value, sizeof(value), "Off");
        std::snprintf(text, sizeof(text),
                      "Plays music from Music Assistant, in step with its other speakers. Off: Music Assistant "
                      "does not see this device.");
        break;
    case SendspinState::Waiting:
        std::snprintf(value, sizeof(value), "Waiting");
        color = t::kTextMuted;
        std::snprintf(text, sizeof(text),
                      "Music Assistant finds this device as %s. When it pairs, a code shows at the top of the "
                      "screen: type it in Music Assistant. Allow unpaired lets any Music Assistant on the "
                      "network play without a code.",
                      g_ss.device);
        break;
    case SendspinState::Pairing:
        if (s.pairing_code[0] != 0) {
            std::snprintf(value, sizeof(value), "Code %s", s.pairing_code);
            color = t::kText;
        } else {
            std::snprintf(value, sizeof(value), "Pairing ...");
        }
        std::snprintf(text, sizeof(text), "%s asks to pair: type the code in Music Assistant.",
                      s.server[0] != 0 ? s.server : "Music Assistant");
        break;
    case SendspinState::NotPaired:
        // the text below names the server: a long name does not fit the row with it
        std::snprintf(value, sizeof(value), "Not paired");
        color = t::kAlert;
        std::snprintf(text, sizeof(text),
                      "%s connected without pairing. Pair the device in Music Assistant (its settings, "
                      "Players), or switch on Allow unpaired.",
                      s.server[0] != 0 ? s.server : "Music Assistant");
        text_color = t::kAlert;
        break;
    case SendspinState::Connected:
        std::snprintf(value, sizeof(value), "%s", s.server[0] != 0 ? s.server : "Music Assistant");
        std::snprintf(text, sizeof(text),
                      "Music Assistant finds this device as %s. Allow unpaired lets any Music Assistant on the "
                      "network play without a code. The delay is set in Music Assistant.",
                      g_ss.device);
        break;
    }
    row_text(g_ss.server_row, value, color);
    row_text(g_ss.group_row, s.group, t::kTextValue);
    std::snprintf(value, sizeof(value), "%u ms", static_cast<unsigned>(s.delay_ms));
    row_text(g_ss.delay_row, value, t::kTextValue);
    lv_label_set_text(g_ss.text, text);
    lv_obj_set_style_text_color(g_ss.text, t::color(text_color), 0);
}

void sendspin_update(lv_timer_t *)
{
    SendspinInfo s{};
    backend().sendspin_info(s);
    sendspin_show(s);
}

void sendspin_store()
{
    backend().set_sendspin(lv_obj_has_state(g_ss.enabled, LV_STATE_CHECKED),
                           lv_obj_has_state(g_ss.unpaired, LV_STATE_CHECKED));
    // the switches show what was asked; the rows follow the state with the next update
    sendspin_update(nullptr);
}

// a row with a switch whose row stays (touch_switch() does not give the row back)
lv_obj_t *switch_row(lv_obj_t *parent, const char *name, bool on, lv_obj_t *&row)
{
    row = t::row(parent, name, "", false, nullptr);
    return t::toggle(row, on, [](lv_event_t *) { sendspin_store(); });
}

void music_assistant_section(lv_obj_t *col)
{
    if (backend().sendspin_info == nullptr) {
        return;
    }
    g_ss = {};
    DeviceInfo device{};
    backend().device_info(device);
    std::snprintf(g_ss.device, sizeof(g_ss.device), "%s", device.name);
    SendspinInfo s{};
    backend().sendspin_info(s);

    section(col, "Music Assistant");
    lv_obj_t *enabled_row = nullptr;
    g_ss.enabled = switch_row(col, "Sendspin", s.enabled, enabled_row);
    g_ss.unpaired = switch_row(col, "Allow unpaired", s.unpaired, g_ss.unpaired_row);
    g_ss.server_row = t::row(col, "Server", "", false, nullptr);
    g_ss.group_row = t::row(col, "Group", "", false, nullptr);
    g_ss.delay_row = t::row(col, "Delay", "", false, nullptr);
    g_ss.buttons = button_row(col);
    t::button(g_ss.buttons, "Forget pairings", [](lv_event_t *) {
        settings::confirm("Forget pairings?",
                          "Every Music Assistant paired with this device has to pair again before it can play here.",
                          "Forget", true, [](void *) { backend().sendspin_forget(); }, nullptr);
    });
    g_ss.text = text_block(col, "");
    sendspin_show(s);

    g_ss.timer = lv_timer_create(sendspin_update, kSendspinMs, nullptr);
    lv_obj_add_event_cb(
        col,
        [](lv_event_t *) {
            lv_timer_del(g_ss.timer);
            g_ss = {};
        },
        LV_EVENT_DELETE, nullptr);
}
#endif

#if CONFIG_HC_AIRPLAY
// ---------------------------------------------------------------------------------- AirPlay

// what the section shows follows the receiver's state, checked this often
constexpr uint32_t kAirplayMs = 1000;

struct Airplay {
    lv_obj_t *enabled = nullptr;
    lv_obj_t *sender_row = nullptr;
    lv_obj_t *text = nullptr;
    lv_timer_t *timer = nullptr;
    char device[24] = {};
    // what the rows show, so they change only when it does
    AirplayInfo shown{};
    bool first = true;
};

Airplay g_ap;

bool same(const AirplayInfo &a, const AirplayInfo &b)
{
    return a.state == b.state && a.enabled == b.enabled && a.controls == b.controls &&
           std::strcmp(a.sender, b.sender) == 0 && std::strcmp(a.client, b.client) == 0;
}

// Off only the switch; on the sender (or "Waiting") and what the device is called in the
// senders' AirPlay list.
void airplay_show(const AirplayInfo &s)
{
    if (!g_ap.first && same(s, g_ap.shown)) {
        return;
    }
    g_ap.first = false;
    g_ap.shown = s;
    set_switch(g_ap.enabled, s.enabled);
    set_visible(g_ap.sender_row, s.enabled);
    char value[64];
    uint32_t color = t::kTextValue;
    char text[320];
    switch (s.state) {
    case AirplayState::Off:
        std::snprintf(value, sizeof(value), "Off");
        std::snprintf(text, sizeof(text),
                      "Plays what an iPhone, iPad or Mac sends over AirPlay. Off: the device is not in their "
                      "AirPlay list.");
        break;
    case AirplayState::Waiting:
        std::snprintf(value, sizeof(value), "Waiting");
        color = t::kTextMuted;
        std::snprintf(text, sizeof(text),
                      "This device is %s in the AirPlay list of an iPhone, iPad or Mac on the network. One "
                      "sender at a time; a new one takes over.",
                      g_ap.device);
        break;
    case AirplayState::Connected:
        std::snprintf(value, sizeof(value), "%s", s.sender);
        std::snprintf(text, sizeof(text),
                      "A sender is connected (%s); its music does not play here now: paused, or other "
                      "music took over.",
                      s.client[0] != 0 ? s.client : "AirPlay");
        break;
    case AirplayState::Playing:
        std::snprintf(value, sizeof(value), "%s, plays", s.sender);
        std::snprintf(text, sizeof(text), "The sender's music plays here (%s). %s", s.client[0] != 0 ? s.client : "AirPlay",
                      s.controls ? "The Player page's controls go to it."
                                 : "It has no remote control: play, pause and next are on the sender.");
        break;
    }
    row_text(g_ap.sender_row, value, color);
    lv_label_set_text(g_ap.text, text);
}

void airplay_update(lv_timer_t *)
{
    AirplayInfo s{};
    backend().airplay_info(s);
    airplay_show(s);
}

void airplay_section(lv_obj_t *col)
{
    if (backend().airplay_info == nullptr) {
        return;
    }
    g_ap = {};
    DeviceInfo device{};
    backend().device_info(device);
    std::snprintf(g_ap.device, sizeof(g_ap.device), "%s", device.name);
    AirplayInfo s{};
    backend().airplay_info(s);

    section(col, "AirPlay");
    lv_obj_t *row = t::row(col, "AirPlay", "", false, nullptr);
    g_ap.enabled = t::toggle(row, s.enabled, [](lv_event_t *) {
        backend().set_airplay(lv_obj_has_state(g_ap.enabled, LV_STATE_CHECKED));
        // the switch shows what was asked; the rows follow the state with the next update
        airplay_update(nullptr);
    });
    g_ap.sender_row = t::row(col, "Sender", "", false, nullptr);
    g_ap.text = text_block(col, "");
    airplay_show(s);

    g_ap.timer = lv_timer_create(airplay_update, kAirplayMs, nullptr);
    lv_obj_add_event_cb(
        col,
        [](lv_event_t *) {
            lv_timer_del(g_ap.timer);
            g_ap = {};
        },
        LV_EVENT_DELETE, nullptr);
}
#endif

// the motor's switch, only with one
void vibration_section(lv_obj_t *col)
{
    if (!sound::vibration_available()) {
        return;
    }
    bool on = false;
    backend().vibration(on);
    section(col, "Vibration");
    // the tap that turns it on pulses already: the feedback comes after the switch changed
    touch_switch(col, "Vibrate", on, [](lv_event_t *event) {
        backend().set_vibration(lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED));
        sound::settings_changed();
    });
    text_block(col, "A short pulse with every tap. Each alarm has a Vibrate switch of its own.");
}

} // namespace

lv_obj_t *volume_card(lv_obj_t *parent)
{
    lv_obj_t *slider = slider_card(parent, "Volume", 0, 100, sound_settings().volume, [](lv_event_t *event) {
        SoundSettings changed = sound_settings();
        changed.volume = static_cast<uint8_t>(lv_slider_get_value(lv_event_get_target(event)));
        store(changed);
    });
    // the new volume to hear: the click when the slider is let go, unless both touch sounds are off
    lv_obj_add_event_cb(
        slider,
        [](lv_event_t *) {
            const SoundSettings s = sound_settings();
            if (backend().play_touch_sound != nullptr && s.volume > 0 && (s.tap_sound || s.slider_sound)) {
                backend().play_touch_sound();
            }
        },
        LV_EVENT_RELEASED, nullptr);
    return slider;
}

Built sound_page(lv_obj_t *content)
{
    lv_obj_t *col = t::column(content);
    if (!sound::available()) {
        vibration_section(col);
        return {"Sound", nullptr};
    }
    const SoundSettings s = sound_settings();
    volume_card(col);

    if (backend().play_touch_sound != nullptr) {
        section(col, "Touch sounds");
        touch_switch(col, "Click on taps", s.tap_sound, [](lv_event_t *event) {
            SoundSettings changed = sound_settings();
            changed.tap_sound = lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
            store(changed);
        });
        touch_switch(col, "Tick on sliders", s.slider_sound, [](lv_event_t *event) {
            SoundSettings changed = sound_settings();
            changed.slider_sound = lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
            store(changed);
        });
    }
    text_block(col, "Touch sounds play at this volume, none at 0 %. The alarm always rings at full volume.");
#if CONFIG_HC_SENDSPIN
    music_assistant_section(col);
#endif
#if CONFIG_HC_AIRPLAY
    airplay_section(col);
#endif
    mic_section(col);
    vibration_section(col);
    return {"Sound", nullptr};
}

} // namespace hc::ui::settings::pages
