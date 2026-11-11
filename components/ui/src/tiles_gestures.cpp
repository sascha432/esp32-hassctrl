// The gestures of a tile (docs/ui/lvgl/lvgl-touch.md, docs/ui/lvgl/lvgl-dashboard.md section 3):
// taps, double taps, the drag of a dimmer and the steps of a climate tile, turned into intents
// through the dashboard.

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "dashboard.hpp"
#include "swipe.hpp"
#include "theme.hpp"
#include "tiles_parts.hpp"

namespace hc::ui::tiles::detail {

namespace {

namespace t = theme;
using core::TileKind;

// a finger has to move this far before a dimmer drag starts; less is a tap
constexpr lv_coord_t kDragStart = 10;
// the time a second tap has to make a double tap of the first
constexpr uint32_t kDoubleTapMs = 300;
// the steps of a climate tile are sent once the taps pause this long
constexpr uint32_t kStepSendMs = 700;

core::EntityIndex entity_of(const View &view)
{
    return view.entity;
}

void send(const View &view, core::IntentKind kind, float value, core::Expectation expected)
{
    core::Intent intent;
    intent.kind = kind;
    intent.entity = entity_of(view);
    intent.value = value;
    dashboard::act(intent, std::move(expected));
}

// the state the tile shows: the pending action's, else the entity's
bool shown_on(const View &view)
{
    const core::Expectation *pending = dashboard::pending(view.entity);
    if (pending != nullptr && !pending->state.empty()) {
        return pending->state == "on";
    }
    return dashboard::state(view.entity).is_on();
}

void toggle(const View &view)
{
    core::Expectation expected;
    expected.state = shown_on(view) ? "off" : "on";
    send(view, core::IntentKind::Toggle, 0, std::move(expected));
}

// A double tap on a lock tile: lock when it is unlocked or open, unlock when it is locked, from the
// state it shows (the pending action's, else the entity's). Jammed, unavailable or unknown: the
// panel opens instead, it says why.
void toggle_lock(const View &view)
{
    const core::Expectation *pending = dashboard::pending(view.entity);
    const std::string_view state = pending != nullptr && !pending->state.empty()
                                       ? std::string_view(pending->state)
                                       : std::string_view(dashboard::state(view.entity).state);
    const bool locked = state == "locked" || state == "locking";
    const bool unlocked = state == "unlocked" || state == "unlocking" || state == "open" || state == "opening";
    if (!locked && !unlocked) {
        dashboard::open_panel(view.tile);
        return;
    }
    core::Expectation expected;
    expected.state = locked ? "unlocked" : "locked";
    send(view, core::IntentKind::SetLock, locked ? core::kUnlock : core::kLock, std::move(expected));
}

// A double tap on a timer tile: cancels a running timer, starts an idle or a paused one (resumed
// with the time it has left), from the state it shows. Unavailable or unknown: the panel opens.
void toggle_timer(const View &view)
{
    const TimerState shown = timer_shown(dashboard::state(view.entity), dashboard::pending(view.entity));
    if (shown == TimerState::Unknown) {
        dashboard::open_panel(view.tile);
        return;
    }
    core::Intent intent;
    intent.kind = core::IntentKind::SetTimer;
    intent.entity = view.entity;
    intent.value = shown == TimerState::Active ? core::kTimerCancel : core::kTimerStart;
    core::Expectation expected;
    expected.state = shown == TimerState::Active ? "idle" : "active";
    dashboard::act(intent, std::move(expected));
}

// A double tap on an automation tile runs its actions, on a script tile the script, or stops
// the script while it runs (what the panel's button does). Unavailable or unknown: the panel opens.
void run(const View &view)
{
    const core::EntityState &state = dashboard::state(view.entity);
    if (!state.known || state.unavailable()) {
        dashboard::open_panel(view.tile);
        return;
    }
    const core::Layout &layout = dashboard::layout();
    const bool script = domain_of(layout.entity_id(layout.tiles[view.tile])) == "script";
    core::Intent intent;
    intent.kind = core::IntentKind::Run;
    intent.entity = view.entity;
    intent.value = script && state.is_on() ? core::kStop : core::kRun;
    core::Expectation expected;
    if (script) {
        // on while it runs; a short script is off again before the next values come, the
        // expectation ends by its timeout then
        expected.state = intent.value == core::kStop ? "off" : "on";
    }
    dashboard::act(intent, std::move(expected));
}

// ------------------------------------------------------------------------- tap and double tap
//
// A tile with a double tap (docs/ui/lvgl/lvgl-dashboard.md section 3) holds its tap back for the
// double tap's time. One finger, so one tap waits at a time: its tile and one timer. The timer is
// the whole rule: a second tap on the tile before it runs is the double tap, else it runs the tap.

View *g_waiting = nullptr;
lv_timer_t *g_wait_timer = nullptr;

bool is_dimmer(const View &view)
{
    return view.kind == TileKind::Light && dashboard::layout().tiles[view.tile].dimmer;
}

// a tap toggles the tile (a switch, a light without `dimmer`); on the others it opens the panel
bool tap_toggles(const View &view)
{
    return view.kind == TileKind::Switch || (view.kind == TileKind::Light && !is_dimmer(view));
}

void double_tap(const View &view)
{
    switch (view.kind) {
    case TileKind::Lock:
        toggle_lock(view);
        break;
    case TileKind::Timer:
        toggle_timer(view);
        break;
    case TileKind::Automation:
        run(view);
        break;
    default:
        // a dimmer switches; a switch and a light without `dimmer` open their panel
        if (is_dimmer(view)) {
            toggle(view);
        } else {
            dashboard::open_panel(view.tile);
        }
        break;
    }
}

void stop_waiting()
{
    g_waiting = nullptr;
    if (g_wait_timer != nullptr) {
        lv_timer_del(g_wait_timer);
        g_wait_timer = nullptr;
    }
}

// The tap that waits acts. Without `panel` the finger has moved on (a tap on another tile, a
// drag, the page changes): a toggle still counts, a panel would open over what came after it.
void end_wait(bool panel)
{
    const View &view = *g_waiting;
    stop_waiting();
    if (!tap_toggles(view)) {
        if (panel) {
            dashboard::open_panel(view.tile);
        }
        return;
    }
    // a finger that came down on the tile again and is still there makes no second tap when it
    // lifts; one that swipes goes on with its swipe
    if (!swipe::active()) {
        t::drop_touch(view.card);
    }
    if (dashboard::state(view.entity).unavailable() && dashboard::pending(view.entity) == nullptr) {
        return;
    }
    toggle(view);
}

void on_wait_timer(lv_timer_t *timer)
{
    lv_timer_del(timer);
    g_wait_timer = nullptr;
    // What the finger did until now is read first: LVGL reads a pointer every 30 ms, and this
    // timer runs before that. Read late, a second press in the last moments of the wait was a new
    // tap when it lifted (a switch toggled twice).
    for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev != nullptr; indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER && indev->driver->read_timer != nullptr) {
            lv_indev_read_timer_cb(indev->driver->read_timer);
        }
    }
    // still the wait of this timer: a tap read just now on another tile has started its own
    if (g_waiting != nullptr && g_wait_timer == nullptr) {
        end_wait(true);
    }
}

// a tap on a tile that has a double tap
void tapped(View &view)
{
    if (g_waiting == &view) {
        stop_waiting();
        double_tap(view);
        return;
    }
    settle();
    g_waiting = &view;
    g_wait_timer = lv_timer_create(on_wait_timer, kDoubleTapMs, nullptr);
}

} // namespace

void on_click(lv_event_t *event)
{
    auto &view = *static_cast<View *>(lv_event_get_user_data(event));
    const core::Layout &layout = dashboard::layout();
    // a tap on another tile: the one that waits is over
    if (g_waiting != &view) {
        settle();
    }
    if (view.tile == core::kNone) {
        dashboard::back();
        return;
    }
    const core::Tile &tile = layout.tiles[view.tile];
    switch (view.kind) {
    case TileKind::Area:
        dashboard::open_page(tile.opens);
        break;
    case TileKind::Media:
        dashboard::open_media(view.tile);
        break;
    case TileKind::Clock:
        dashboard::open_alarm();
        break;
    case TileKind::Switch:
    case TileKind::Light:
    case TileKind::Lock:
    case TileKind::Timer:
    case TileKind::Automation:
        // tiles with a double tap (docs/ui/lvgl/lvgl-dashboard.md section 3): a switch or a light
        // toggles on a tap and opens its panel on a double tap; a lock, a timer and an automation
        // open their panel on a tap and act on a double tap
        tapped(view);
        break;
    case TileKind::Button: {
        core::Intent intent;
        intent.kind = core::IntentKind::Press;
        intent.entity = view.entity;
        dashboard::act(intent, {});
        break;
    }
    case TileKind::Climate:
    case TileKind::Sensor:
    case TileKind::Picture:
    case TileKind::Weather:
        dashboard::open_panel(view.tile);
        break;
    default:
        break;
    }
}

namespace {

int level_of(const View &view, lv_coord_t y)
{
    lv_area_t area;
    lv_obj_get_coords(view.card, &area);
    const int height = std::max(1, static_cast<int>(lv_area_get_height(&area)));
    return std::clamp((area.y2 - y) * 100 / height, 0, 100);
}

} // namespace

void on_dimmer(lv_event_t *event)
{
    auto &view = *static_cast<View *>(lv_event_get_user_data(event));
    lv_indev_t *indev = lv_indev_get_act();
    lv_point_t point{};
    if (indev != nullptr) {
        lv_indev_get_point(indev, &point);
    }
    switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED:
        view.press_x = point.x;
        view.press_y = point.y;
        view.dragging = false;
        break;
    case LV_EVENT_PRESSING:
        // a drag that goes more up or down than sideways; a sideways one is a swipe of the page
        if (!view.dragging && !swipe::active() && std::abs(point.y - view.press_y) >= kDragStart &&
            std::abs(point.y - view.press_y) > std::abs(point.x - view.press_x)) {
            view.dragging = true;
            // a tap just before the drag opens no panel: the drag is what the finger does now
            settle();
        }
        if (view.dragging) {
            view.drag_level = level_of(view, point.y);
            dashboard::redraw(view.entity);
        }
        break;
    case LV_EVENT_RELEASED: {
        if (view.dragging) {
            view.dragging = false;
            core::Expectation expected;
            expected.state = view.drag_level > 0 ? "on" : "off";
            if (view.drag_level > 0) {
                expected.brightness = static_cast<int16_t>((view.drag_level * 255 + 50) / 100);
            }
            send(view, core::IntentKind::SetLevel, static_cast<float>(view.drag_level), std::move(expected));
            break;
        }
        // a tap opens the light panel, a double tap switches the light
        tapped(view);
        break;
    }
    case LV_EVENT_PRESS_LOST:
        // the touch was taken away (a panel opened under the finger): no level is sent, the tile
        // shows the light's own again
        if (view.dragging) {
            view.dragging = false;
            dashboard::redraw(view.entity);
        }
        break;
    default:
        break;
    }
}

void on_step_send(lv_timer_t *timer)
{
    auto &view = *static_cast<View *>(timer->user_data);
    view.send_timer = nullptr;
    lv_timer_del(timer);
    core::Expectation expected;
    expected.target = view.step_target;
    send(view, core::IntentKind::SetTemperature, view.step_target, std::move(expected));
}

void on_step(lv_event_t *event)
{
    auto &view = *static_cast<View *>(lv_event_get_user_data(event));
    const core::EntityState &state = dashboard::state(view.entity);
    if (state.unavailable() || std::isnan(state.target)) {
        return;
    }
    const core::Tile &tile = dashboard::layout().tiles[view.tile];
    const float step = climate_step(tile, state);
    const core::Expectation *pending = dashboard::pending(view.entity);
    float target = view.send_timer != nullptr ? view.step_target
                   : pending != nullptr && !std::isnan(pending->target) ? pending->target
                                                                         : state.target;
    target += lv_event_get_target(event) == view.plus ? step : -step;
    target = std::round(target / step) * step;
    if (!std::isnan(state.min_temp)) {
        target = std::max(target, state.min_temp);
    }
    if (!std::isnan(state.max_temp)) {
        target = std::min(target, state.max_temp);
    }
    view.step_target = target;
    // shown at once as pending, sent when the taps pause
    core::Expectation expected;
    expected.target = target;
    dashboard::expect(view.entity, std::move(expected));
    if (view.send_timer != nullptr) {
        lv_timer_reset(view.send_timer);
    } else {
        view.send_timer = lv_timer_create(on_step_send, kStepSendMs, &view);
    }
}

} // namespace hc::ui::tiles::detail

namespace hc::ui::tiles {

void settle()
{
    if (detail::g_waiting != nullptr) {
        detail::end_wait(false);
    }
}

void forget(const View &view)
{
    if (detail::g_waiting == &view) {
        detail::stop_waiting();
    }
}

} // namespace hc::ui::tiles
