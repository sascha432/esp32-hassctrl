# Screen design (LVGL)

The values below are the ones in the code. The design guide of
every LVGL screen: the dashboard, the panels, Settings, the first setup and the alarm. Read it
before adding or changing a screen. The screens themselves are described in
[lvgl-dashboard.md](lvgl-dashboard.md), [lvgl-panels.md](lvgl-panels.md),
[lvgl-camera.md](lvgl-camera.md) and [lvgl-settings.md](lvgl-settings.md); gestures, touch targets
and the touch feedback in [lvgl-touch.md](lvgl-touch.md). Terms: [README](../README.md).

## 1. Principles

* **Dark only**, the look of the firmware this one was ported from.
  Flat cards on a near-black background, orange for "on", cyan for "on its way", red for errors.
* **One theme in code.** Colors, fonts, sizes and the common widgets come from
  `components/ui/src/theme.hpp` (`hc::ui::theme`, `namespace t = theme;` in the page files). A
  screen does not write a hex color, pick a Montserrat font or style a widget itself. A new color
  or size goes into `theme.hpp` and into this document first. The panels' shared parts are in
  `panel.hpp` (section 7). Only the bring-up test screen (`test_screen.cpp`) has its own colors.
* **Adapts, never drawn per board.** Layouts use flex and the display's size, so one build fits
  480 x 320, 320 x 480 and 800 x 480 in both orientations (section 6). What differs between
  boards is a flag of `hc::ui::Options`, filled from the board's `Info::ui_*` (section 6), never a
  board name in `ui`.
* **Plain LVGL.** `ui` has no ESP-IDF calls; everything else comes through `hc::ui::Backend`
  (`hc/ui/backend.hpp`, filled in `main/ui_backend.cpp`). The same sources run in the Windows
  version (`python tools/sim.py`), where screens are reviewed first.
* **LVGL 8.4** ([architecture.md](../../architecture.md) section 7.1; LVGL 9 was measured and not
  adopted). The analog clock's face is drawn by hand, not an `lv_meter`.
* **Large buffers on the large heap** (`hc::memory`, PSRAM where the board has it): images, the
  color wheel, histories. They are freed when their control goes. LVGL's own heap holds widgets.
* **English only**, texts as in section 9.

## 2. Colors

| Name | `theme::` | Value | Use |
| --- | --- | --- | --- |
| background | `kBackground` | `#0b0f14` | screen and page background |
| bar | `kBar` | `#12181f` | status bar |
| card | `kCard` | `#182029` | cards, list rows, tiles, buttons |
| card alt | `kCardAlt` | `#161d25` | second card shade, unavailable tiles |
| border | `kBorder` | `#2b3844` | borders, separators, slider and switch track, pressed rows |
| text | `kText` | `#ffffff` | primary text, slider and switch knobs |
| text value | `kTextValue` | `#c8d4dd` | values in rows, paragraphs |
| text label | `kTextLabel` | `#7fa8c9` | labels, captions, the `>` of a row, off icons, the dots of the other pages at 50 % (`kText` for the shown page; lvgl-dashboard.md section 9) |
| text muted | `kTextMuted` | `#4d6274` | disabled, hints |
| active | `kActive` | `#ff8000` | on state, pressed buttons, slider fill, switch on; a pressed active tile is 30 % darker |
| alert | `kAlert` | `#ff8000` | notes and status lines |
| error | `kError` | `#ff0000` | errors, destructive buttons |
| lock unlocked / locked / jammed | `kLockUnlocked`, `kLockLocked`, `kLockJammed` | `#4caf50`, `#ff8000`, `#ff0000` | the lock's tile, panel and timeline |
| accent | `kAccent` | `#00ffff` | an action on its way (the runner, a pending setpoint), the sensor graph |
| rain | `kRain` | `#4aa3e8` | precipitation on the weather panel's forecast page: the chance and its bars (60 %) |

Colors with one owner, kept next to their code: the edit mode's "fits" outline `0x2ecc71`
(`edit_mode.cpp`), the splash's logo colors (`splash.cpp`), the dialog veil black at 80 %
(`panel.cpp`), the alert strip at 90 % (`overlay.cpp`). The body of a panel dialog is `kDialog`
(0x161d25): lighter than the page it lies on, darker than its cards.

QR codes are always drawn black on a white card with a quiet zone (`theme::qr_card`), also in the
dark theme: phone cameras do not read light-on-dark codes reliably.

## 3. Typography

Montserrat, LVGL's built-in fonts. LVGL cannot scale fonts, so each size is a font in flash;
a board builds only the sizes it uses (its `sdkconfig.defaults`). The built-in fonts hold only ASCII
and LVGL's symbols, so the theme's fonts are `hc_text_<size>` (`tools/build_icons.py`): the rest of
Latin-1 (umlauts, accents, ß, °, ·), en and em dash, the quotes, ellipsis and euro, with the built-in
font of the same size as fallback for the rest and its line height, so the layout is the same (an
accented capital may stick out by 1 px). Text outside that, such as Cyrillic or emoji, draws nothing. Two sets, chosen once at the
start by `Options::large_fonts`:

| `theme::` | Normal | Large | Use |
| --- | --- | --- | --- |
| `font_small()` | 12 | 16 | hints, units, captions, the small tile names |
| `font_normal()` | 14 | 18 | buttons, row values, the status bar |
| `font_medium()` | 16 | 20 | row labels, form fields, large tile names |
| `font_large()` | 20 | 26 | dialog titles, small tile values |
| `font_huge()` | 28 | 36 | large readouts: tile values, panel values, setpoints |
| `font_item()` | 14 | 24 | the items of the panels' lists |
| `font_digits_48()`, `font_digits_72()` | 48, 72 | the same | the time of the clock tile; digits only (" -0123456789:APM", Montserrat Medium), generated by `tools/build_icons.py` next to the icon fonts |

A width that holds text (a column of labels, a chip) is `theme::scaled(px)`: `px` with the normal
set, 30 % more with the large one.

**Settings mode** (large-font boards only, the JC4880P443C): while Settings are open
(`settings::open()` to `close()`) `theme::set_settings_mode(true)` makes fonts, gaps, rows and
panels another 28 % larger. Fonts 18 / 22 / 24 / 32 for small / normal / medium / large, 34 huge and 28 for
the items (Montserrat 22, 32 and 34 are built in additionally); sizes go through `theme::dim(px)`,
`row_height()`, `pad()`, `radius()` and `status_bar_height()` (128 %), `scaled()` becomes 155 %.
Dashboard and panels keep the large set.

One-line texts whose width comes from the layout are set with `theme::line_text()`: a text that is
too wide ends in `...` and is fitted again when the display turns (LVGL's `LV_LABEL_LONG_DOT` cuts
at spaces first). A tile value that does not fit steps down through the font sizes instead
([lvgl-dashboard.md](lvgl-dashboard.md) section 3).

MDI icons are fonts too (section 5).

## 4. Sizes

Reference: 480 x 320 at about 165 DPI (3.5 inch, WT32-SC01).

| Item | Size | Where |
| --- | --- | --- |
| status bar | 36 px high | `theme::kStatusBarHeight` |
| list row, button | 44 px high; a button at least 96 px wide | `theme::kRowHeight` |
| page padding | 8 px, 6 px between rows | `theme::kPad`, `theme::column()` |
| card, row and button radius | 12 px | `theme::kRadius` |
| tile radius | 8 px | `tiles.cpp` |
| dashboard margin, tile gap | 8 px, 4 px (7 px with `Options::tile_gap` on the P4) | `dashboard.cpp` |
| switch | 52 x 28 px | `theme::toggle()` |
| panel steppers | 64 px round, 80 px in the P4's dialogs | `panel::kStepSize` |
| popup | 200 x 200 px square at the display's center | `settings::popup()` |
| touch target | at least 44 x 44 px, about 7 mm | [lvgl-touch.md](lvgl-touch.md) section 1 |

Sizes are pixels, not scaled by DPI (`lv_dpx()` is not used): the boards are 3.5 inch at
165 DPI, except the JC4880P443C (4.3 inch, 217 DPI), which takes the large fonts and larger panel
parts through its options instead (section 6).

## 5. Icons

Material Design Icons 7.4.47 as subset fonts (`tools/build_icons.py`, `components/ui/src/fonts/`),
24 px (4 bpp: tiles, buttons, inline) and 48 px (2 bpp: large tiles, panels). The names are the
icon list of `core` (`components/core/src/icons.cpp`) plus `UI_GLYPHS` of `build_icons.py`, the
glyphs the screens draw themselves; `icons.cpp` of `ui` maps a name to its glyph. A glyph that is
not in the list is not in the firmware: add it there and run `python tools/build_icons.py`, which
also writes `web/icons.svg`, so an icon looks the same on the screen and in the web UI (CLAUDE.md).
LVGL's `LV_SYMBOL_*` are used only for the plain arrows of rows and the keyboard.

## 6. Resolutions, orientation and boards

The layout adapts to the display and is not drawn per board. Every board runs in landscape and in
portrait; with an orientation sensor the screen turns with the device, otherwise the
rotation is set in Settings, Display ([architecture.md](../../architecture.md) section 8.1).
Turning the display builds the shown screen again in the new size.

| Board | Native | Diagonal | DPI | Options |
| --- | --- | --- | --- | --- |
| WT32-SC01 | 480 x 320 | 3.5" | 165 | reference |
| JC3248W535 | 320 x 480 | 3.5" | 165 | none |
| JC4880P443C | 480 x 800 | 4.3" | 217 | `slide_pages`, `panel_dialogs`, `large_fonts`, `tile_gap` 7 |

The TTGO T4 (240 x 320, no touch) is a test device, not a layout target.

`hc::ui::Options` (`hc/ui/ui.hpp`, from `board::Info::ui_*` in `main.cpp`, from the `--size`
preset in the Windows version):

| Option | Effect |
| --- | --- |
| `slide_pages` | an area page slides in and out (250 ms); on every board (a swipe fires the slide), `false` switches without the animation |
| `panel_dialogs` | the panels are a dialog of 620 x 420 (440 x 600 in portrait) over the dimmed page, with a quarter larger buttons |
| `large_fonts` | the large font set (section 3) |
| `tile_gap` | the gap between tiles |

Rules for a page:

* **Portrait**: two-column pages (welcome, hotspot) stack their columns, the QR code below the
  text (`theme::split()` switches when the display turns). Lists and forms stay one column. The
  keyboard is full width. The dashboard uses the transposed grid (lvgl-dashboard.md section 2).
* A text that a person types on a phone (a hotspot name, a password, an address) is never cut:
  `theme::caption_value()` wraps it below its caption.
* A window that must not move when the display turns (the rotation popup) has a fixed size at the
  center and places its children with `lv_obj_align()`, no layout.

## 7. Building blocks

Every Settings page and every setup screen is built from these; a new page uses them before
writing its own.

| Function | What it makes |
| --- | --- |
| `theme::plain(parent)` | an object without the default theme's styles, not scrollable: the base of every custom part |
| `theme::label(parent, text, font, color)` | a label in a theme font and color |
| `theme::column(parent)` | the page body: a column that fills the parent, padded, scrolls vertically |
| `theme::row(parent, name, value, opens_page, callback)` | a 44 px card row: name left (up to 60 %), value right, `>` when it opens a page; without a callback it takes no touches |
| `theme::row_value(row)` | the value label of a row, set with `line_text()` |
| `theme::toggle(row, on, callback)` | a switch; in a row without an action the whole row flips it |
| `theme::slider(parent, min, max, value)` | a slider; it takes touches up to 16 px past its ends |
| `theme::button(parent, text, callback, data, danger)` | a 44 px button, card colored, red when `danger` |
| `theme::caption_value(parent, caption, value)` | a small caption with its value wrapped below it |
| `theme::split(content)` | a text column and a second child (a QR code) side by side or stacked |
| `theme::qr_card(parent, data, size)`, `theme::wifi_qr_text()` | a QR code on a white card; the Wi-Fi join text |
| `pages::section(parent, text)` | the small caption above a group of rows |
| `pages::text_block(parent, text, color)` | a wrapped paragraph over the full width |
| `pages::slider_card(...)` | name and value in one line, the slider over the full width below |
| `pages::text_area()`, `set_form()`, `focus_area()` | form fields with the on-screen keyboard |
| `settings::confirm(title, text, action, danger, ...)` | the modal question: Cancel left, the action right |
| `settings::popup(title, timeout_ms, on_close)` | a small square window with controls at the center that closes by a tap outside or a timeout; not for messages (section 8) |
| `overlay::show(text, color, ms)` | an event message in the alert strip (section 8) |
| `panel::card`, `step_button`, `slider_track`, `list`, `list_fill`, `layout_options` | the parts of the panels (`panel.hpp`) |

How a Settings page is built (`settings_pages.hpp`): a builder fills `content` and returns
`Built{title, refresh}`; the framework calls `refresh` every second while the page is shown, so a
page updates its labels from the `Backend` there and builds itself again with `settings::reload()`
only when its structure changed. A page leads to another with `settings::push(Page::...)`. A form
with unsaved input calls `settings::set_form_dirty(true)`, which stops the 5 minute timeout.

Layers: the dashboard and Settings are screens; the pull-down zone, the alert strip, popups and the
alarm lie on `lv_layer_top()`; the wake blocker of a dark screen on `lv_layer_sys()`.

Every tap target is either an LVGL input widget or a plain object marked with
`sound::tappable()`, so it clicks and vibrates ([lvgl-touch.md](lvgl-touch.md) section 3).

## 8. Messages

Every message on the screen has one place:

| What | Where | How |
| --- | --- | --- |
| an error or a note that needs no answer: a state (Wi-Fi, Home Assistant, the hint) or an event (a stream stopped, an edit not saved) | the **alert strip** at the top center | `overlay::show(text)` for an event; the states are picked by `overlay.cpp` itself |
| a question before an action | the **confirmation dialog**: Cancel left, the action right (red when it destroys something) | `settings::confirm()` |
| a few controls that belong together (the rotation) | the **popup**, a small square at the center | `settings::popup()`, never for a message |
| the state of a Settings page (connecting, a wrong password) | a line in the page itself | `pages::text_block()`, updated by the page's refresh |

The alert strip ([lvgl-dashboard.md](lvgl-dashboard.md) section 1.1):

* Black at 90 % (at 60 % the tiles showed through) with rounded bottom corners, as wide as its text up to 90 % of the display, the
  text in `font_normal()`, wrapped and centered, at most 3 lines (a longer one ends in "...",
  `kStripLines`). It starts with a symbol: `LV_SYMBOL_WARNING`
  for an error, `LV_SYMBOL_WIFI` while connecting, `LV_SYMBOL_DOWN` for the hint. The text color
  says its weight: `kAlert` for problems, `kTextValue` for progress, `kTextLabel` for the hint.
* **It slides down from the top** when it appears (250 ms, easing out) and back up when it goes
  (easing in). A new text on a strip that is there replaces the old one without a slide.
* Music Assistant's pairing code (Sendspin) is the first of the state messages: "♫ Pair with
  <server>" in `kTextValue`, the six digits in `font_huge()` below it ("482 913") and "Type this
  code in Music Assistant" in `font_small()`, `kTextLabel`. It wakes the screen when it comes, stays
  until Music Assistant paired or gave up, and a tap opens Settings, Sound (which shows the code
  too: Settings cover the strip).
* One message at a time: an event message before the state messages, a newer event replaces
  the older one (no new slide, only the text changes); then Wi-Fi problems, connecting, Home
  Assistant problems, the hint. An event message stays 5 s, or, for something that goes on,
  until its code clears it (`overlay::show(text, color, 0)`, `overlay::clear()`): the strip
  follows the state ("Stream stopped, retrying", "Stream loading ...") and slides away when it
  is over. No second indicator (spinner) for the same thing.
* A failed action the user can repeat stays in the strip, red, starting with the reload icon
  (`LV_SYMBOL_REFRESH`): "⟳ Stream failed: unreachable". A tap on it repeats the action
  (`overlay::show(..., on_tap)`) at once. Meanwhile the code keeps trying by itself (the
  stream: every 10 s), so the failure ends without a tap when its cause is gone.
* A tap on any other event message closes it; a tap on a state message opens its Settings page;
  a drag down from it opens Settings like the pull-down zone.
* It lies on `lv_layer_top()` over the dashboard, the panels and the camera view. Controls at the
  top center stay below `max(overlay::kZoneHeight, overlay::strip_bottom())` and follow it with
  `overlay::on_strip_moved()` (the camera view's buttons): a message of two lines must not cover
  them. While the dashboard is edited it shows event messages only, over the edit bar; with
  Settings or the first setup open it is gone.
* **An event message is one short line**: what happened, at most 28
  characters after the symbol, so it fits on one line at 320 px ("Stream stopped, retrying",
  "Changes not saved"). Never the technical reason: that goes into the log (`LV_LOG_WARN`, on
  the web UI's Logs page). No period, sentence case (section 9).

## 9. Texts

* Sentence case: "Choose Wi-Fi", "Add network", not "Add Network". Titles without a period.
* The terms of [README](../README.md): Wi-Fi, Hotspot, Settings, Home Assistant. Never AP or STA
  on a screen.
* A running action ends in `...` with a space: "Connecting to Home-Net ...", "Scanning for
  Wi-Fi ...". "Loading..." in the panels is the one exception.
* Errors say what is wrong in words, from the driver's reason: "The password is wrong.", not an
  error code. A tap on an error leads to the page that fixes it.
* Buttons name the action: "Connect", "New password", "Reset"; a confirmation repeats it on its
  action button. Destructive actions say what is lost ("All settings, networks and the Home
  Assistant token are deleted.").
* Units with a space: `25.4 °C`, `60 %`, `5 min`; a bare degree sign without one (the setpoint
  `21.5°`). Times as `07:30`, `--:--` without a clock.
* States of Home Assistant as words with a capital (`heat_cool` is "Heat cool"); binary sensors in
  the words of their device class (lvgl-dashboard.md section 4).

## 10. Checklist for a new or changed screen

1. Wireframe or description in the screen's document (README "How to read the wireframes").
2. Built from section 7 and the colors and fonts of `theme`; new values added to `theme.hpp` and
   section 2 or 3 first.
3. Landscape and portrait, the normal and the large fonts: in the Windows version
   (`python tools/sim.py`, every `--size`, the rotate key) and on the boards.
4. Every tap target 44 px, marked tappable; drags do not start the pull-down
   ([lvgl-touch.md](lvgl-touch.md)).
5. Texts as section 9; long texts cut with `line_text()` or wrapped. Errors and notes in the
   alert strip (section 8) as one short line, the reason in the log; rendered at every size: the
   strip must not cover a control.
6. On the board under test: a screenshot with `tools/screenshot.py`, and the free internal RAM in
   the log before and after.
7. The screen's document and [TODO](../../TODO.md) updated in the same commit.

## 11. Open points

* Montserrat 28 costs 37 KB of flash for the values; a subset (digits, units, the state words) is
  possible if flash gets tight.
* To explore: replace the fixed sizes, the pixel thresholds and the board options of section 6
  with one rule set from the board's DPI and how the unit is used (hand held or mounted), to
  make the code simpler ([TODO.md](../../TODO.md), "Next steps").
