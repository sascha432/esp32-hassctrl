#pragma once

// The look of the screens (docs/ui/lvgl/lvgl-design.md): colors and sizes of the old firmware, and
// the small building blocks every page uses.

#include <cstddef>
#include <cstdint>

#include "lvgl.h"

namespace hc::ui::theme {

constexpr uint32_t kBackground = 0x0b0f14;
constexpr uint32_t kBar = 0x12181f;
constexpr uint32_t kCard = 0x182029;
constexpr uint32_t kCardAlt = 0x161d25;
// the body of a panel dialog (JC4880P443C): lighter than the page it lies on, so the dialog stands
// out of the dimmed page, darker than its cards
constexpr uint32_t kDialog = 0x161d25;
constexpr uint32_t kBorder = 0x2b3844;
constexpr uint32_t kText = 0xffffff;
constexpr uint32_t kTextValue = 0xc8d4dd;
constexpr uint32_t kTextLabel = 0x7fa8c9;
constexpr uint32_t kTextMuted = 0x4d6274;
constexpr uint32_t kActive = 0xff8000;
constexpr uint32_t kAlert = 0xff8000;
constexpr uint32_t kError = 0xff0000;
// cyan: an action on its way (the runner, a pending value; lvgl-dashboard.md section 4), the sensor graph
constexpr uint32_t kAccent = 0x00ffff;
// a lock in the tile, the panel and the timeline (your choice, 2026-10-11)
constexpr uint32_t kLockUnlocked = 0x4caf50;
constexpr uint32_t kLockLocked = kActive;
constexpr uint32_t kLockJammed = kError;
// a paused timer in the timeline of the timer panel (active is orange, idle the border)
constexpr uint32_t kTimerPaused = kTextLabel;
// precipitation in the forecast page of the weather panel: the chance and its bars
constexpr uint32_t kRain = 0x4aa3e8;

constexpr lv_coord_t kStatusBarHeight = 36;
constexpr lv_coord_t kRowHeight = 44;
constexpr lv_coord_t kPad = 8;
constexpr lv_coord_t kRadius = 12;

// Montserrat 12, 14, 16, 20 and 28 (the values of the tiles and panels); with
// Options::large_fonts 16, 18, 20, 26 and 36, about 28 % larger. Chosen once by ui::start(),
// before anything is built. font_item() is the text of the panels' list items: the normal font,
// Montserrat 24 with the large fonts.
void use_large_fonts(bool large);
const lv_font_t &font_small();
const lv_font_t &font_normal();
const lv_font_t &font_medium();
const lv_font_t &font_large();
const lv_font_t &font_huge();
const lv_font_t &font_item();
// The digits of the clock tile, 48 and 72 px (tools/build_icons.py): only " -0123456789:APM", so
// they are small; the same in both font sets.
const lv_font_t &font_digits_48();
const lv_font_t &font_digits_72();
// a size that holds text (a column of labels, a chip): `px` at the normal fonts, about 30 % more
// with the large ones
lv_coord_t scaled(lv_coord_t px);

// Settings mode (large-font boards only, the 800x480 JC4880P443C): while Settings are open, fonts
// (18, 22, 24, 32, 34 and 28 for the items), gaps, rows and panels are another 28 % larger. Switched
// by settings::open()/close(); a no-op where the large fonts are off or not built in.
void set_settings_mode(bool on);
// `px` times the current metric scale (100 %, 128 % in settings mode)
lv_coord_t dim(lv_coord_t px);
// kStatusBarHeight, kRowHeight, kPad and kRadius at the current metric scale
lv_coord_t status_bar_height();
lv_coord_t row_height();
lv_coord_t pad();
lv_coord_t radius();

lv_color_t color(uint32_t hex);

// an object without the default theme styles
lv_obj_t *plain(lv_obj_t *parent);

// An image of `pixels` (width x height lv_color_t, kept alive by the caller) for lv_img_set_src.
// LVGL keeps what it read of a source by its address: before the pixels change or are freed,
// lv_img_cache_invalidate_src(&dsc).
void image_dsc(lv_img_dsc_t &dsc, const void *pixels, uint16_t width, uint16_t height);

lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t &font, uint32_t text_color);

// The touch that is down on `on` (every touch that is down, without `on`) counts for nothing more
// until it lifts: no drag, no click (lv_indev_wait_release; its object gets LV_EVENT_PRESS_LOST
// when the finger lifts). For what appears or acts under a finger that came down for something else.
void drop_touch(lv_obj_t *on = nullptr);

// One line of `text` in a draw callback (LV_EVENT_DRAW_MAIN), from x, y in `width`, aligned in it
// as a label's text: for views of many values drawn by one object instead of a label per value.
void draw_text(lv_draw_ctx_t *ctx, const char *text, const lv_font_t &font, uint32_t text_color, int x, int y, int width,
               lv_text_align_t align);

// Sets the text of a one-line label whose width comes from the layout (flex grow): a text that is
// too wide ends in "...". LVGL's LV_LABEL_LONG_DOT wraps at spaces first, which leaves "1..." of
// "1  My network". The text is kept and fitted again when the label's size changes. With
// `smaller`, a text too wide for the label's font takes that font first and is cut only if it
// still does not fit.
void line_text(lv_obj_t *label, const char *text, const lv_font_t *smaller = nullptr);

// A list row of kRowHeight over the full width: a label on the left, an optional value, and a
// ">" when `opens_page`. Clicking it sends LV_EVENT_CLICKED to `callback`.
lv_obj_t *row(lv_obj_t *parent, const char *text, const char *value, bool opens_page, lv_event_cb_t callback,
              void *user_data = nullptr);

// the value label of a row made by row(); its text is set with line_text()
lv_obj_t *row_value(lv_obj_t *row);

// a flat button of kRowHeight; `danger` paints it in the error color
lv_obj_t *button(lv_obj_t *parent, const char *text, lv_event_cb_t callback, void *user_data = nullptr,
                 bool danger = false);

// A switch styled like the theme. In a row without an action (row() with no callback) a tap
// anywhere on the row flips it.
lv_obj_t *toggle(lv_obj_t *parent, bool on, lv_event_cb_t callback, void *user_data = nullptr);

// a slider styled like the theme
lv_obj_t *slider(lv_obj_t *parent, int32_t min, int32_t max, int32_t value);

// A roller of the numbers 0 to count - 1 ("00", "01", ...; count up to 100), three rows seen, the
// selected one in the accent color; 80 px wide, scaled
lv_obj_t *roller(lv_obj_t *parent, int count, int value);

// a column container that fills the parent and scrolls vertically
lv_obj_t *column(lv_obj_t *parent);

// A small caption with its value wrapped below it, for narrow columns where a name and a value
// side by side would cut the value (addresses, versions). Returns the value label.
lv_obj_t *caption_value(lv_obj_t *parent, const char *caption, const char *value,
                        const lv_font_t &font = font_normal());

// A white card with a QR code: dark on light with a quiet zone, also in the dark theme
// (docs/ui/lvgl/lvgl-design.md section 2).
lv_obj_t *qr_card(lv_obj_t *parent, const char *data, lv_coord_t size);

// the Wi-Fi QR code format: WIFI:T:WPA;S:<ssid>;P:<password>;; with \ ; , : " escaped
void wifi_qr_text(char *out, size_t size, const char *ssid, const char *password);

// A scrolling column whose first child is a text column; the caller adds a second child (a QR
// code). Landscape: side by side; portrait: below each other; switches when the display turns.
lv_obj_t *split(lv_obj_t *content);

} // namespace hc::ui::theme
